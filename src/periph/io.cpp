#include "periph/io.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace vb {

// ---------------------------------------------------------------- LEDs

void Leds::start(uint64_t t) {
    cur_.assign(pins_.size(), false);
    for (size_t i = 0; i < pins_.size(); ++i) cur_[i] = pins_[i].get();
    meter_.init(pins_.size(), t);
    meter_.update(cur_, t);
}

void Leds::on_change(uint64_t t) {
    bool ch = false;
    for (size_t i = 0; i < pins_.size(); ++i) {
        bool v = pins_[i].get();
        if (v != cur_[i]) {
            ch = true;
            break;
        }
    }
    if (!ch) return;
    for (size_t i = 0; i < pins_.size(); ++i) cur_[i] = pins_[i].get();
    meter_.update(cur_, t);
}

void Leds::window(uint64_t t) {
    meter_.window(t, tmp_);
    for (size_t i = 0; i < tmp_.size(); ++i) out_->set(i, tmp_[i]);
}

// ---------------------------------------------------------------- 7-segment
// Channels: digits*8 segment channels (segment lit while its digit is enabled), then one
// channel per digit for the anode itself. A segment's brightness is its on-time relative to
// its digit's on-time, so the result does not depend on how short the refresh pulses are.

void SevenSeg::start(uint64_t t) {
    cur_.assign(an_.size() * 9, false);
    meter_.init(cur_.size(), t);
    on_change(t);
}

void SevenSeg::on_change(uint64_t t) {
    bool changed = false;
    size_t nd = an_.size();
    for (size_t d = 0; d < nd; ++d) {
        bool a = an_[d] && (an_[d].get() != an_al_);
        if (cur_[nd * 8 + d] != a) {
            cur_[nd * 8 + d] = a;
            changed = true;
        }
        for (size_t s = 0; s < 8; ++s) {
            bool on = a && s < segs_.size() && segs_[s] && (segs_[s].get() != seg_al_);
            if (cur_[d * 8 + s] != on) {
                cur_[d * 8 + s] = on;
                changed = true;
            }
        }
    }
    if (changed) meter_.update(cur_, t);
}

void SevenSeg::window(uint64_t t) {
    meter_.window(t, tmp_);
    size_t nd = an_.size();
    for (size_t d = 0; d < nd; ++d) {
        float an = tmp_[nd * 8 + d];
        for (size_t s = 0; s < 8; ++s) {
            // Digits enabled less than 0.5 % of the time are treated as off (stray glitches).
            float v = an > 0.005f ? tmp_[d * 8 + s] / an : 0.f;
            out_->set(d * 8 + s, std::min(1.f, v));
        }
    }
}

// ---------------------------------------------------------------- UART

void Uart::start(uint64_t t) {
    bit_ps_ = 1e12 / (baud_ > 0 ? baud_ : 115200);
    level_ = tx_ ? tx_.get() : true;
    bit_ = -1;
    rx_.set(true);  // idle line is high
    tx_busy_until_ = t;
}

void Uart::sample_until(uint64_t t) {
    while (bit_ >= 0 && next_sample_ < static_cast<double>(t)) {
        if (bit_ == 0) {
            if (level_) {  // false start
                bit_ = -1;
                return;
            }
        } else if (bit_ <= 8) {
            shift_ = static_cast<uint8_t>((shift_ >> 1) | (level_ ? 0x80 : 0));
        } else {
            if (level_) ch_->push_from_fpga(shift_);
            bit_ = -1;
            return;
        }
        ++bit_;
        next_sample_ += bit_ps_;
    }
}

void Uart::on_change(uint64_t t) {
    if (!tx_) return;
    bool v = tx_.get();
    if (v == level_) return;
    sample_until(t);
    if (bit_ < 0 && level_ && !v) {  // falling edge: start bit
        bit_ = 0;
        shift_ = 0;
        next_sample_ = static_cast<double>(t) + bit_ps_ / 2;
    }
    level_ = v;
}

void Uart::tick(uint64_t t, Scheduler& sched) {
    sample_until(t);
    if (!rx_ || t < tx_busy_until_) return;
    uint8_t b;
    if (!ch_->pop_to_fpga(b)) return;
    double t0 = static_cast<double>(std::max(t, tx_busy_until_)) + bit_ps_;
    auto at = [&](int i) { return static_cast<uint64_t>(std::llround(t0 + i * bit_ps_)); };
    sched.add_event({at(0), rx_, false, "uart start"});
    for (int i = 0; i < 8; ++i) sched.add_event({at(1 + i), rx_, ((b >> i) & 1) != 0, "uart data"});
    sched.add_event({at(9), rx_, true, "uart stop"});
    tx_busy_until_ = at(10);
}

// ---------------------------------------------------------------- PS/2 keyboard

void Ps2Keyboard::start(uint64_t t) {
    clk_.set(true);  // idle: both lines high
    data_.set(true);
    busy_until_ = t;
}

void Ps2Keyboard::tick(uint64_t t, Scheduler& sched) {
    if (t < busy_until_) return;
    uint8_t b;
    if (!ch_->pop_to_fpga(b)) return;
    const uint64_t half = 40ull * 1000 * 1000;  // 40 us: 12.5 kHz clock
    uint64_t t0 = std::max(t, busy_until_) + half;
    int ones = 0;
    for (int i = 0; i < 8; ++i) ones += (b >> i) & 1;
    bool bits[11];
    bits[0] = false;  // start
    for (int i = 0; i < 8; ++i) bits[1 + i] = (b >> i) & 1;
    bits[9] = (ones % 2) == 0;  // odd parity
    bits[10] = true;            // stop
    for (int i = 0; i < 11; ++i) {
        uint64_t ti = t0 + static_cast<uint64_t>(i) * 2 * half;
        sched.add_event({ti, data_, bits[i], "ps2 data"});           // data changes while clk is high
        sched.add_event({ti + half / 2, clk_, false, "ps2 clk"});    // device pulls clock low
        sched.add_event({ti + half / 2 + half, clk_, true, "ps2 clk"});
    }
    sched.add_event({t0 + 22 * half, data_, true, "ps2 idle"});
    busy_until_ = t0 + 22 * half + 4 * half;  // gap between bytes
}

namespace {
struct Ps2Key {
    const char* name;
    uint8_t code;
    bool ext;
};
const Ps2Key kPs2Keys[] = {
    {"a", 0x1C, false}, {"b", 0x32, false}, {"c", 0x21, false}, {"d", 0x23, false}, {"e", 0x24, false},
    {"f", 0x2B, false}, {"g", 0x34, false}, {"h", 0x33, false}, {"i", 0x43, false}, {"j", 0x3B, false},
    {"k", 0x42, false}, {"l", 0x4B, false}, {"m", 0x3A, false}, {"n", 0x31, false}, {"o", 0x44, false},
    {"p", 0x4D, false}, {"q", 0x15, false}, {"r", 0x2D, false}, {"s", 0x1B, false}, {"t", 0x2C, false},
    {"u", 0x3C, false}, {"v", 0x2A, false}, {"w", 0x1D, false}, {"x", 0x22, false}, {"y", 0x35, false},
    {"z", 0x1A, false}, {"0", 0x45, false}, {"1", 0x16, false}, {"2", 0x1E, false}, {"3", 0x26, false},
    {"4", 0x25, false}, {"5", 0x2E, false}, {"6", 0x36, false}, {"7", 0x3D, false}, {"8", 0x3E, false},
    {"9", 0x46, false}, {"space", 0x29, false}, {"enter", 0x5A, false}, {"return", 0x5A, false},
    {"escape", 0x76, false}, {"esc", 0x76, false}, {"backspace", 0x66, false}, {"tab", 0x0D, false},
    {"left shift", 0x12, false}, {"shift", 0x12, false}, {"right shift", 0x59, false},
    {"left ctrl", 0x14, false}, {"ctrl", 0x14, false}, {"left alt", 0x11, false}, {"alt", 0x11, false},
    {"right ctrl", 0x14, true}, {"right alt", 0x11, true}, {"caps lock", 0x58, false},
    {"-", 0x4E, false}, {"=", 0x55, false}, {"[", 0x54, false}, {"]", 0x5B, false}, {"\\", 0x5D, false},
    {";", 0x4C, false}, {"'", 0x52, false}, {"`", 0x0E, false}, {",", 0x41, false}, {".", 0x49, false},
    {"/", 0x4A, false}, {"f1", 0x05, false}, {"f2", 0x06, false}, {"f3", 0x04, false}, {"f4", 0x0C, false},
    {"f9", 0x01, false}, {"f10", 0x09, false}, {"f11", 0x78, false}, {"f12", 0x07, false},
    {"up", 0x75, true}, {"down", 0x72, true}, {"left", 0x6B, true}, {"right", 0x74, true},
    {"insert", 0x70, true}, {"delete", 0x71, true}, {"home", 0x6C, true}, {"end", 0x69, true},
    {"page up", 0x7D, true}, {"page down", 0x7A, true}, {"keypad enter", 0x5A, true},
};
const Ps2Key* find_ps2(const std::string& key) {
    std::string k;
    for (char c : key) k += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (auto& e : kPs2Keys)
        if (k == e.name) return &e;
    return nullptr;
}
}  // namespace

std::vector<uint8_t> ps2_make_code(const std::string& key) {
    auto* e = find_ps2(key);
    if (!e) return {};
    if (e->ext) return {0xE0, e->code};
    return {e->code};
}

std::vector<uint8_t> ps2_break_code(const std::string& key) {
    auto* e = find_ps2(key);
    if (!e) return {};
    if (e->ext) return {0xE0, 0xF0, e->code};
    return {0xF0, e->code};
}

}  // namespace vb

#include "periph/io.h"

#include <algorithm>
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

void SevenSeg::start(uint64_t t) {
    cur_.assign(an_.size() * 8, false);
    meter_.init(cur_.size(), t);
    on_change(t);
}

void SevenSeg::on_change(uint64_t t) {
    bool changed = false;
    for (size_t d = 0; d < an_.size(); ++d) {
        bool a = an_[d] && (an_[d].get() != an_al_);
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
    // Multiplexed digits are each lit 1/N of the time; the eye integrates that, so scale up.
    float n = static_cast<float>(std::max<size_t>(1, an_.size()));
    for (size_t i = 0; i < tmp_.size(); ++i) out_->set(i, std::min(1.f, tmp_[i] * n));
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
    sched.events.push_back({at(0), rx_, false, "uart start"});
    for (int i = 0; i < 8; ++i) sched.events.push_back({at(1 + i), rx_, ((b >> i) & 1) != 0, "uart data"});
    sched.events.push_back({at(9), rx_, true, "uart stop"});
    tx_busy_until_ = at(10);
}

}  // namespace vb

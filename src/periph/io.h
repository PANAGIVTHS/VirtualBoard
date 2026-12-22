// Output peripherals other than VGA: LEDs (duty-cycle brightness), multiplexed 7-segment
// displays (persistence of vision) and a UART receiver/transmitter. All work in simulated time.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "runtime/pins.h"
#include "runtime/scheduler.h"

namespace vb {

// Brightness values published to the UI. Written by the sim thread, read by the UI.
class LevelArray {
public:
    void resize(size_t n) {
        n_ = n;
        v_ = std::make_unique<std::atomic<float>[]>(n ? n : 1);
        for (size_t i = 0; i < n; ++i) v_[i].store(0.f);
    }
    size_t size() const { return n_; }
    float get(size_t i) const { return i < n_ ? v_[i].load(std::memory_order_relaxed) : 0.f; }
    void set(size_t i, float x) {
        if (i < n_) v_[i].store(x, std::memory_order_relaxed);
    }

private:
    size_t n_ = 0;
    std::unique_ptr<std::atomic<float>[]> v_;
};

// Time-weighted "on" fraction of a set of bits over a window.
class DutyMeter {
public:
    void init(size_t n, uint64_t t) {
        on_.assign(n, 0);
        last_.assign(n, false);
        since_ = t;
        win_start_ = t;
    }
    // `cur` holds the new levels at time t.
    void update(const std::vector<bool>& cur, uint64_t t) {
        for (size_t i = 0; i < on_.size(); ++i)
            if (last_[i]) on_[i] += t - since_;
        since_ = t;
        last_ = cur;
    }
    // Close the window at t; writes fractions in [0,1] to `out` and starts a new window.
    void window(uint64_t t, std::vector<float>& out) {
        update(last_, t);
        uint64_t dur = t - win_start_;
        out.resize(on_.size());
        for (size_t i = 0; i < on_.size(); ++i) {
            out[i] = dur ? static_cast<float>(static_cast<double>(on_[i]) / static_cast<double>(dur)) : (last_[i] ? 1.f : 0.f);
            on_[i] = 0;
        }
        win_start_ = t;
    }
    uint64_t window_start() const { return win_start_; }

private:
    std::vector<uint64_t> on_;
    std::vector<bool> last_;
    uint64_t since_ = 0, win_start_ = 0;
};

class Leds {
public:
    Leds(std::vector<PinRef> pins, LevelArray* out) : pins_(std::move(pins)), out_(out) {}
    void start(uint64_t t);
    void on_change(uint64_t t);
    void window(uint64_t t);
    // Current pin levels (not averaged), LED 0 first.
    std::vector<bool> levels() const {
        std::vector<bool> v;
        for (auto& p : pins_) v.push_back(p.get());
        return v;
    }

private:
    std::vector<PinRef> pins_;
    LevelArray* out_;
    DutyMeter meter_;
    std::vector<bool> cur_;
    std::vector<float> tmp_;
};

class SevenSeg {
public:
    // out: digits * 8 brightness values (segments a..g, dp), digit 0 = rightmost
    SevenSeg(std::vector<PinRef> segs, std::vector<PinRef> anodes, bool seg_al, bool an_al, LevelArray* out)
        : segs_(std::move(segs)), an_(std::move(anodes)), seg_al_(seg_al), an_al_(an_al), out_(out) {}
    void start(uint64_t t);
    void on_change(uint64_t t);
    void window(uint64_t t);

private:
    std::vector<PinRef> segs_, an_;
    bool seg_al_, an_al_;
    LevelArray* out_;
    DutyMeter meter_;
    std::vector<bool> cur_;
    std::vector<float> tmp_;
};

// UART text exchange with the UI.
class UartChannel {
public:
    void push_rx_text(const std::string& s) {
        std::lock_guard<std::mutex> l(mu_);
        for (char c : s) to_fpga_.push_back(static_cast<uint8_t>(c));
    }
    bool pop_to_fpga(uint8_t& b) {
        std::lock_guard<std::mutex> l(mu_);
        if (to_fpga_.empty()) return false;
        b = to_fpga_.front();
        to_fpga_.pop_front();
        return true;
    }
    void push_from_fpga(uint8_t b) {
        std::lock_guard<std::mutex> l(mu_);
        from_fpga_.push_back(static_cast<char>(b));
        ++total_rx_;
    }
    std::string take_from_fpga() {
        std::lock_guard<std::mutex> l(mu_);
        std::string s;
        s.swap(from_fpga_);
        return s;
    }
    uint64_t total_from_fpga() {
        std::lock_guard<std::mutex> l(mu_);
        return total_rx_;
    }

private:
    std::mutex mu_;
    std::deque<uint8_t> to_fpga_;
    std::string from_fpga_;
    uint64_t total_rx_ = 0;
};

// PS/2 keyboard (device side): sends scan-code bytes to the design on PS/2 clock/data, with
// the standard 11-bit frames (start, 8 data LSB first, odd parity, stop) at ~12.5 kHz.
class Ps2Keyboard {
public:
    Ps2Keyboard(PinRef clk, PinRef data, UartChannel* ch) : clk_(clk), data_(data), ch_(ch) {}
    void start(uint64_t t);
    void tick(uint64_t t, Scheduler& sched);

private:
    PinRef clk_, data_;
    UartChannel* ch_;
    uint64_t busy_until_ = 0;
};

// Set-2 scan codes for a key name ("a", "1", "space", "enter", "up", ...). Returns the make
// code bytes (with E0 prefix for extended keys) or an empty vector.
std::vector<uint8_t> ps2_make_code(const std::string& key);
std::vector<uint8_t> ps2_break_code(const std::string& key);

class Uart {
public:
    Uart(PinRef tx, PinRef rx, int baud, UartChannel* ch) : tx_(tx), rx_(rx), baud_(baud), ch_(ch) {}
    void start(uint64_t t);
    void on_change(uint64_t t);
    // Decode pending bits up to t and feed queued host bytes into the scheduler.
    void tick(uint64_t t, Scheduler& sched);
    int baud() const { return baud_; }

private:
    void sample_until(uint64_t t);
    PinRef tx_, rx_;
    int baud_;
    UartChannel* ch_;
    double bit_ps_ = 0;
    bool level_ = true;
    // receiver state (design -> host)
    int bit_ = -1;  // -1 idle, 0 = start bit, 1..8 data, 9 stop
    double next_sample_ = 0;
    uint8_t shift_ = 0;
    // transmitter state (host -> design)
    uint64_t tx_busy_until_ = 0;
};

}  // namespace vb

// VGA monitor model: locks onto HSYNC/VSYNC like a real monitor, detects polarity and mode from
// the measured timing, and samples the colour pins at pixel centres in simulated time.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "runtime/pins.h"

namespace vb {

struct VgaMode {
    const char* name;
    double pixclk_mhz;
    int hvis, hfp, hsync, hbp;
    int vvis, vfp, vsync, vbp;
    int htotal() const { return hvis + hfp + hsync + hbp; }
    int vtotal() const { return vvis + vfp + vsync + vbp; }
    double hfreq() const { return pixclk_mhz * 1e6 / htotal(); }
};
const std::vector<VgaMode>& vga_modes();
// Best mode for a measured line frequency (Hz) and line count; nullptr when nothing fits.
const VgaMode* match_vga_mode(double hfreq, int lines, const std::string& forced = "");

struct Frame {
    enum Status { NoSignal, OutOfRange, Ok };
    Status status = NoSignal;
    int w = 0, h = 0;
    std::vector<uint32_t> px;  // ARGB8888, row major
    double hfreq = 0, vfreq = 0;
    int lines = 0;
    bool hs_active_high = false, vs_active_high = false;
    std::string mode;
    uint64_t seq = 0;      // frame counter (Ok frames)
    uint64_t sim_ps = 0;   // simulated time of the frame
};

// Hand-over of the latest frame from the sim thread to the UI (double buffered).
class FrameExchange {
public:
    void publish(Frame& f) {
        std::lock_guard<std::mutex> l(mu_);
        latest_.status = f.status;
        latest_.w = f.w;
        latest_.h = f.h;
        latest_.px = f.px;
        latest_.hfreq = f.hfreq;
        latest_.vfreq = f.vfreq;
        latest_.lines = f.lines;
        latest_.hs_active_high = f.hs_active_high;
        latest_.vs_active_high = f.vs_active_high;
        latest_.mode = f.mode;
        latest_.seq = f.seq;
        latest_.sim_ps = f.sim_ps;
        fresh_ = true;
    }
    // Returns true (and fills `out`) when a new frame arrived since the last call.
    bool take(Frame& out) {
        std::lock_guard<std::mutex> l(mu_);
        if (!fresh_) return false;
        std::swap(out, latest_);
        fresh_ = false;
        return true;
    }

private:
    std::mutex mu_;
    Frame latest_;
    bool fresh_ = false;
};

class VgaMonitor {
public:
    // `red/green/blue` are per board pin (LSB first); unconnected pins are empty PinRefs.
    VgaMonitor(std::vector<PinRef> red, std::vector<PinRef> green, std::vector<PinRef> blue, PinRef hsync,
               PinRef vsync, std::string forced_mode, FrameExchange* out);

    // Call after every eval in which a watched output changed.
    void on_change(uint64_t t);
    // Call periodically (any rate): handles NO SIGNAL and status updates.
    void tick(uint64_t t);

    uint64_t frames() const { return frame_.seq; }
    const Frame& current() const { return frame_; }
    bool locked() const { return mode_ != nullptr; }

private:
    uint32_t read_color() const;
    void flush(uint64_t t1);
    void on_hsync(uint64_t t);
    void on_vsync(uint64_t t);
    void publish_status(uint64_t t, Frame::Status s);

    std::vector<PinRef> r_, g_, b_;
    PinRef hs_, vs_;
    std::string forced_;
    FrameExchange* out_;
    uint8_t lut_r_[256], lut_g_[256], lut_b_[256];

    // sync tracking (times in ps)
    struct Sync {
        bool level = false, known = false;
        uint64_t last_edge = 0;
        uint64_t high = 0, low = 0;  // last measured durations
        bool active_high = false, polarity_known = false;
        uint64_t pulse_start = 0;
        uint64_t pulse_start_prev = 0;
        bool have_pulse = false;
    };
    Sync hsync_, vsync_;
    bool update_sync(Sync& s, bool v, uint64_t t);  // true on pulse start

    uint64_t line_period_ = 0;  // last measured, ps
    uint64_t last_hpulse_ = 0;
    int line_ = -1000000;       // line index since vsync pulse start
    int lines_since_vs_ = 0;
    uint64_t line_start_ = 0;
    uint64_t frame_period_ = 0;
    int frame_lines_ = 0;
    bool have_vs_ = false;

    const VgaMode* mode_ = nullptr;
    const VgaMode* candidate_ = nullptr;
    int candidate_count_ = 0;
    double pix_ps_ = 0;
    int hoff_ = 0, voff_ = 0;

    long debug_ = 0;  // VBOARD_VGA_DEBUG=N prints the first N pin changes after lock
    uint32_t color_ = 0xFF000000u;
    uint64_t seg_start_ = 0;
    uint64_t last_status_ = 0;

    Frame frame_;
};

}  // namespace vb

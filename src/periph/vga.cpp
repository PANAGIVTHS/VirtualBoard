#include "periph/vga.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "common/util.h"

namespace vb {

const std::vector<VgaMode>& vga_modes() {
    // name, pixclk, hvis, hfp, hsync, hbp, vvis, vfp, vsync, vbp
    static const std::vector<VgaMode> m = {
        {"640x480@60", 25.175, 640, 16, 96, 48, 480, 10, 2, 33},
        {"640x480@60 (521 lines)", 25.175, 640, 16, 96, 48, 480, 10, 2, 29},
        {"640x480@72", 31.5, 640, 24, 40, 128, 480, 9, 3, 28},
        {"640x480@75", 31.5, 640, 16, 64, 120, 480, 1, 3, 16},
        {"640x400@70", 25.175, 640, 16, 96, 48, 400, 12, 2, 35},
        {"720x400@70", 28.322, 720, 18, 108, 54, 400, 12, 2, 35},
        {"800x600@56", 36.0, 800, 24, 72, 128, 600, 1, 2, 22},
        {"800x600@60", 40.0, 800, 40, 128, 88, 600, 1, 4, 23},
        {"800x600@72", 50.0, 800, 56, 120, 64, 600, 37, 6, 23},
        {"800x600@75", 49.5, 800, 16, 80, 160, 600, 1, 3, 21},
        {"1024x768@60", 65.0, 1024, 24, 136, 160, 768, 3, 6, 29},
        {"1024x768@70", 75.0, 1024, 24, 136, 144, 768, 3, 6, 29},
        {"1024x768@75", 78.75, 1024, 16, 96, 176, 768, 1, 3, 28},
        {"1280x720@60", 74.25, 1280, 110, 40, 220, 720, 5, 5, 20},
        {"1280x800@60", 83.5, 1280, 72, 128, 200, 800, 3, 6, 22},
        {"1280x1024@60", 108.0, 1280, 48, 112, 248, 1024, 1, 3, 38},
        {"1920x1080@60", 148.5, 1920, 88, 44, 148, 1080, 4, 5, 36},
    };
    return m;
}

const VgaMode* match_vga_mode(double hfreq, int lines, const std::string& forced) {
    const VgaMode* best = nullptr;
    double best_score = 1e9;
    for (auto& m : vga_modes()) {
        if (!forced.empty() && !starts_with(m.name, forced)) continue;
        double eh = std::fabs(hfreq / m.hfreq() - 1.0);
        int ev = std::abs(lines - m.vtotal());
        if (eh > 0.03 || ev > 4) continue;
        double score = eh * 100.0 + ev;
        if (score < best_score) {
            best_score = score;
            best = &m;
        }
    }
    return best;
}

static void make_lut(uint8_t* lut, size_t bits) {
    if (bits > 8) bits = 8;
    unsigned maxv = (1u << bits) - 1;
    for (unsigned v = 0; v < 256; ++v) lut[v] = maxv ? static_cast<uint8_t>(((v & maxv) * 255u) / maxv) : 0;
}

VgaMonitor::VgaMonitor(std::vector<PinRef> red, std::vector<PinRef> green, std::vector<PinRef> blue, PinRef hsync,
                       PinRef vsync, std::string forced_mode, FrameExchange* out)
    : r_(std::move(red)), g_(std::move(green)), b_(std::move(blue)), hs_(hsync), vs_(vsync),
      forced_(std::move(forced_mode)), out_(out) {
    make_lut(lut_r_, r_.size());
    make_lut(lut_g_, g_.size());
    make_lut(lut_b_, b_.size());
    if (const char* d = std::getenv("VBOARD_VGA_DEBUG")) debug_ = std::atol(d);
}

uint32_t VgaMonitor::read_color() const {
    unsigned r = 0, g = 0, b = 0;
    for (size_t i = 0; i < r_.size() && i < 8; ++i) r |= static_cast<unsigned>(r_[i].get()) << i;
    for (size_t i = 0; i < g_.size() && i < 8; ++i) g |= static_cast<unsigned>(g_[i].get()) << i;
    for (size_t i = 0; i < b_.size() && i < 8; ++i) b |= static_cast<unsigned>(b_[i].get()) << i;
    return 0xFF000000u | (static_cast<uint32_t>(lut_r_[r]) << 16) | (static_cast<uint32_t>(lut_g_[g]) << 8) |
           lut_b_[b];
}

bool VgaMonitor::update_sync(Sync& s, bool v, uint64_t t) {
    if (!s.known) {
        s.known = true;
        s.level = v;
        s.last_edge = t;
        return false;
    }
    if (v == s.level) return false;
    uint64_t dur = t - s.last_edge;
    if (s.level) s.high = dur;
    else s.low = dur;
    s.level = v;
    s.last_edge = t;
    if (s.high && s.low) {
        s.active_high = s.high < s.low;
        s.polarity_known = true;
    }
    if (s.polarity_known && v == s.active_high) {
        s.pulse_start = t;
        s.have_pulse = true;
        return true;
    }
    return false;
}

void VgaMonitor::on_change(uint64_t t) {
    bool hs = hs_.get(), vs = vs_.get();
    uint32_t c = read_color();
    if (c == color_ && hs == hsync_.level && vs == vsync_.level && hsync_.known && vsync_.known) return;
    if (debug_ > 0 && mode_) {
        --debug_;
        std::fprintf(stderr, "vga t=%.3fus line=%d x=%.1f rgb=%06x hs=%d vs=%d\n", t / 1e6, line_ - voff_,
                     pix_ps_ > 0 ? (static_cast<double>(t - line_start_) / pix_ps_ - hoff_) : 0.0, c & 0xFFFFFF, hs, vs);
    }
    flush(t);
    bool hp = update_sync(hsync_, hs, t);
    bool vp = update_sync(vsync_, vs, t);
    if (hp) on_hsync(t);
    if (vp) on_vsync(t);
    color_ = c;
    seg_start_ = t;
}

void VgaMonitor::flush(uint64_t t1) {
    if (!mode_ || pix_ps_ <= 0) return;
    int row = line_ - voff_;
    if (row < 0 || row >= frame_.h) return;
    double ls = static_cast<double>(line_start_);
    double a = (static_cast<double>(seg_start_) - ls) / pix_ps_ - hoff_ - 0.5;
    double b = (static_cast<double>(t1) - ls) / pix_ps_ - hoff_ - 0.5;
    long x0 = static_cast<long>(std::ceil(a)), x1 = static_cast<long>(std::ceil(b));
    if (x0 < 0) x0 = 0;
    if (x1 > frame_.w) x1 = frame_.w;
    uint32_t* p = frame_.px.data() + static_cast<size_t>(row) * static_cast<size_t>(frame_.w);
    for (long x = x0; x < x1; ++x) p[x] = color_;
}

void VgaMonitor::on_hsync(uint64_t t) {
    if (last_hpulse_ && t > last_hpulse_) line_period_ = t - last_hpulse_;
    last_hpulse_ = t;
    ++line_;
    line_start_ = t;
}

void VgaMonitor::on_vsync(uint64_t t) {
    bool current_is_zero = line_period_ && (t - line_start_) < line_period_ / 2;
    int lines = current_is_zero ? line_ : line_ + 1;
    bool full = have_vs_ && line_ >= 0;
    if (have_vs_) {
        frame_period_ = t - vsync_.pulse_start_prev;
        frame_lines_ = lines;
    }
    vsync_.pulse_start_prev = t;
    have_vs_ = true;
    line_ = current_is_zero ? 0 : -1;

    const VgaMode* m = nullptr;
    if (frame_lines_ > 0 && line_period_ > 0) m = match_vga_mode(1e12 / static_cast<double>(line_period_), frame_lines_, forced_);
    if (m == candidate_) {
        ++candidate_count_;
    } else {
        candidate_ = m;
        candidate_count_ = 1;
    }
    bool was_locked = mode_ != nullptr && mode_ == m;
    // One full frame measured between two VSYNC pulses is enough to lock.
    if (m && candidate_count_ >= 1) {
        if (mode_ != m) {
            mode_ = m;
            frame_.w = m->hvis;
            frame_.h = m->vvis;
            frame_.px.assign(static_cast<size_t>(frame_.w) * static_cast<size_t>(frame_.h), 0xFF000000u);
            hoff_ = m->hsync + m->hbp;
            voff_ = m->vsync + m->vbp;
        }
        pix_ps_ = static_cast<double>(line_period_) / m->htotal();
    } else if (!m && candidate_count_ >= 2) {
        mode_ = nullptr;
    }

    frame_.hfreq = line_period_ ? 1e12 / static_cast<double>(line_period_) : 0;
    frame_.vfreq = frame_period_ ? 1e12 / static_cast<double>(frame_period_) : 0;
    frame_.lines = frame_lines_;
    frame_.hs_active_high = hsync_.active_high;
    frame_.vs_active_high = vsync_.active_high;
    if (mode_ && was_locked && full) {
        frame_.status = Frame::Ok;
        frame_.mode = mode_->name;
        ++frame_.seq;
        frame_.sim_ps = t;
        out_->publish(frame_);
        last_status_ = t;
    } else if (!mode_ && frame_lines_ > 0 && candidate_count_ >= 2) {
        publish_status(t, Frame::OutOfRange);
    }
}

void VgaMonitor::publish_status(uint64_t t, Frame::Status s) {
    Frame f;
    f.status = s;
    f.hfreq = s == Frame::NoSignal ? 0 : frame_.hfreq;
    f.vfreq = s == Frame::NoSignal ? 0 : frame_.vfreq;
    f.lines = s == Frame::NoSignal ? 0 : frame_.lines;
    f.seq = frame_.seq;
    f.sim_ps = t;
    out_->publish(f);
    last_status_ = t;
}

void VgaMonitor::tick(uint64_t t) {
    const uint64_t timeout = 50ull * 1000 * 1000 * 1000;  // 50 ms without HSYNC = no signal
    const uint64_t status_every = 16ull * 1000 * 1000 * 1000;
    bool no_signal = !hsync_.have_pulse || t - last_hpulse_ > timeout;
    if (no_signal) {
        if (mode_) {
            mode_ = nullptr;
            candidate_ = nullptr;
            candidate_count_ = 0;
            have_vs_ = false;
            frame_lines_ = 0;
        }
        if (t - last_status_ >= status_every || last_status_ == 0) publish_status(t, Frame::NoSignal);
        return;
    }
    // Sync present but no stable frame timing (e.g. VSYNC missing).
    bool vs_lost = !vsync_.have_pulse || t - vsync_.pulse_start > timeout;
    if ((vs_lost || !mode_) && t - last_status_ >= status_every) {
        if (vs_lost) {
            mode_ = nullptr;
            have_vs_ = false;
        }
        publish_status(t, candidate_count_ >= 2 || vs_lost ? Frame::OutOfRange : Frame::NoSignal);
    }
}

}  // namespace vb

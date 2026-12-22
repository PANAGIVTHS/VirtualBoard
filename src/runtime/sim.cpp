#include "runtime/sim.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <thread>

#include "common/util.h"
#include "runtime/clockgen.h"

namespace vb {

using Clock = std::chrono::steady_clock;

void SimShared::log_line(const std::string& s) {
    std::lock_guard<std::mutex> l(log_mu);
    log.push_back(s);
}

Sim::Sim(ModelFactory factory, Wiring wiring, SimOptions opt)
    : factory_(factory), wiring_(std::move(wiring)), opt_(std::move(opt)) {
    shared_.realtime = opt_.realtime;
    shared_.leds.resize(wiring_.leds.size());
    shared_.seg.resize(wiring_.sevenseg.present ? wiring_.sevenseg.anodes.size() * 8 : 0);
}

Sim::~Sim() {
    if (model_) model_->trace_close();
}

std::vector<std::string> Sim::port_report() const { return report_; }

bool Sim::start(std::string* err) {
    // Tear down in dependency order: peripherals hold pointers into the model.
    vga_.reset();
    leds_.reset();
    seg_.reset();
    uart_.reset();
    sched_ = Scheduler{};
    watch_ = OutputWatch{};
    if (model_) model_->trace_close();
    model_.reset();
    ClockGenRegistry::get().clear();

    model_ = factory_();
    if (!model_) {
        if (err) *err = "model factory failed";
        return false;
    }
    report_.clear();
    bind_all();

    // Initial evaluation at t=0 runs `initial` blocks; clock managers register themselves here.
    seen_input_seq_ = ~0u;
    apply_inputs();
    model_->set_time_ps(0);
    model_->eval();

    // Clock-manager outputs become scheduler clocks.
    for (auto& g : ClockGenRegistry::get().snapshot()) {
        if (g.clkin_period_ns <= 0) {
            // CLKIN1_PERIOD not set: assume the stand-in is fed by the first board clock.
            double ns = sched_.clocks.empty() ? 10.0 : sched_.clocks[0].period_ps / 1000.0;
            report_.push_back(strprintf("warning: %s %s has no CLKIN1_PERIOD; assuming %.4g ns", g.kind.c_str(),
                                        g.scope.c_str(), ns));
            g.clkin_period_ns = ns;
        }
        if (!g.clk) {
            report_.push_back("warning: " + g.kind + " " + g.scope + ": stand-in has no vb_clk register");
            continue;
        }
        report_.push_back(strprintf("%s %s: CLKIN %.4g MHz, VCO %.4g MHz", g.kind.c_str(), g.scope.c_str(),
                                    1000.0 / g.clkin_period_ns, g.vco_mhz()));
        for (int i = 0; i < 8; ++i) {
            const auto& o = g.out[static_cast<size_t>(i)];
            if (!o.set) continue;
            if (static_cast<size_t>(i / 8) >= g.clk_bytes) continue;
            if (o.divide == 1.0) {
                if (opt_.verbose) report_.push_back(strprintf("  CLKOUT%d: divide 1, treated as unused", i));
                continue;
            }
            double period = g.out_period_ps(i);
            double first = period * (1.0 + o.phase_deg / 360.0);
            PinRef pin;
            pin.p = g.clk + i / 8;
            pin.mask = static_cast<uint8_t>(1u << (i % 8));
            // Share a scheduler entry with an identical clock.
            bool merged = false;
            for (auto& c : sched_.clocks)
                if (std::fabs(c.period_ps - period) < 0.5 && std::fabs(c.first_ps - first) < 0.5 &&
                    std::fabs(c.high_ps - period * o.duty) < 0.5) {
                    c.targets.push_back(pin);
                    merged = true;
                }
            if (!merged) {
                SimClock c;
                c.name = strprintf("%s.CLKOUT%d", g.scope.c_str(), i);
                c.period_ps = period;
                c.high_ps = period * o.duty;
                c.first_ps = first;
                c.targets.push_back(pin);
                sched_.clocks.push_back(c);
            }
            report_.push_back(strprintf("  CLKOUT%d: %.6g MHz (divide %.4g, phase %.4g deg)", i, 1e6 / period,
                                        o.divide, o.phase_deg));
        }
        if (g.locked) {
            PinRef lk;
            lk.p = g.locked;
            lk.mask = 1;
            uint64_t when = static_cast<uint64_t>(g.clkin_period_ns * 1000.0 * 64);
            sched_.events.push_back({when, lk, true, g.scope + " LOCKED"});
        }
    }
    for (auto& c : sched_.clocks) c.reset();
    if (sched_.clocks.empty()) report_.push_back("warning: no clock is wired; only combinational logic will update");

    // Re-evaluate so the clock-reset values settle before t>0.
    model_->eval();

    // Output watch + peripherals start
    for (int i = 0; i < static_cast<int>(model_->ports().size()); ++i)
        if (model_->ports()[static_cast<size_t>(i)].dir != PortDir::In) watch_.add_port(*model_, i);
    if (vga_) vga_->on_change(0);
    if (leds_) leds_->start(0);
    if (seg_) seg_->start(0);
    if (uart_) uart_->start(0);

    if (!opt_.trace_path.empty()) {
        if (model_->trace_supported() && model_->trace_open(opt_.trace_path.c_str())) {
            tracing_ = true;
            report_.push_back("tracing to " + opt_.trace_path);
        } else {
            report_.push_back("warning: tracing unavailable (build with --trace)");
        }
    }
    shared_.tracing = tracing_;
    shared_.finished = false;
    win_start_ps_ = 0;
    win_start_wall_ = Clock::now();
    stats_wall_ = Clock::now();
    stats_ps_ = 0;
    stats_edges_ = 0;
    evals_ = 0;
    return true;
}

void Sim::bind_all() {
    const Model& m = *model_;
    std::set<int> bound_inputs;
    auto pins_of = [&](const Binds& bs, const std::string& what, bool input) {
        std::vector<PinRef> v;
        for (auto& b : bs) {
            std::string why;
            PinRef p = resolve_pin(m, b, &why);
            if (!p) {
                report_.push_back("warning: " + what + ": " + why);
                continue;
            }
            PortDir d = m.ports()[static_cast<size_t>(p.port)].dir;
            if (input && d == PortDir::Out) {
                report_.push_back("warning: " + what + " drives " + b.str() + ", which is an output; ignored");
                continue;
            }
            if (!input && d == PortDir::In) {
                report_.push_back("warning: " + what + " reads " + b.str() + ", which is an input; ignored");
                continue;
            }
            if (input) bound_inputs.insert(p.port);
            v.push_back(p);
        }
        return v;
    };
    auto first = [&](const Binds& bs, const std::string& what, bool input) {
        auto v = pins_of(bs, what, input);
        return v.empty() ? PinRef{} : v[0];
    };

    // Board clocks
    for (auto& c : wiring_.clocks) {
        auto pins = pins_of(c.binds, "clock " + c.name, true);
        if (pins.empty() || c.freq_hz <= 0) continue;
        SimClock k;
        k.name = c.name + " (" + c.binds[0].port + ")";
        k.period_ps = 1e12 / c.freq_hz;
        k.high_ps = k.period_ps / 2;
        k.first_ps = k.period_ps;
        k.targets = pins;
        sched_.clocks.push_back(k);
        report_.push_back(strprintf("clock %s: %s at %.6g MHz", c.name.c_str(), c.binds[0].str().c_str(),
                                    c.freq_hz / 1e6));
    }

    // Inputs
    sw_pins_.clear();
    btn_pins_.clear();
    btn_active_low_.clear();
    for (auto& s : wiring_.switches) sw_pins_.push_back(pins_of(s.binds, "switch " + s.name, true));
    for (auto& b : wiring_.buttons) {
        btn_pins_.push_back(pins_of(b.binds, "button " + b.name, true));
        btn_active_low_.push_back(b.active_low);
    }

    // VGA
    if (wiring_.vga.present) {
        auto chan = [&](const std::vector<Binds>& v, const char* n) {
            std::vector<PinRef> out;
            for (size_t i = 0; i < v.size(); ++i) out.push_back(first(v[i], strprintf("VGA %s[%zu]", n, i), false));
            return out;
        };
        auto r = chan(wiring_.vga.red, "red"), g = chan(wiring_.vga.green, "green"), b = chan(wiring_.vga.blue, "blue");
        PinRef hs = first(wiring_.vga.hsync, "VGA hsync", false), vs = first(wiring_.vga.vsync, "VGA vsync", false);
        if (hs && vs) {
            vga_ = std::make_unique<VgaMonitor>(r, g, b, hs, vs, wiring_.vga.mode, &shared_.frames);
            report_.push_back("VGA monitor: " + wiring_.vga.hsync[0].str() + " / " + wiring_.vga.vsync[0].str());
        }
    }
    // LEDs
    if (!wiring_.leds.empty()) {
        std::vector<PinRef> pins;
        for (auto& l : wiring_.leds) pins.push_back(first(l.binds, "LED " + l.name, false));
        leds_ = std::make_unique<Leds>(pins, &shared_.leds);
    }
    // 7-seg
    if (wiring_.sevenseg.present) {
        std::vector<PinRef> segs, ans;
        bool any = false;
        for (size_t i = 0; i < wiring_.sevenseg.segments.size(); ++i) {
            segs.push_back(first(wiring_.sevenseg.segments[i], strprintf("7-seg segment %zu", i), false));
            any |= static_cast<bool>(segs.back());
        }
        for (size_t i = 0; i < wiring_.sevenseg.anodes.size(); ++i)
            ans.push_back(first(wiring_.sevenseg.anodes[i], strprintf("7-seg anode %zu", i), false));
        if (any)
            seg_ = std::make_unique<SevenSeg>(segs, ans, wiring_.sevenseg.seg_active_low, wiring_.sevenseg.an_active_low,
                                              &shared_.seg);
    }
    // UART
    if (wiring_.uart.present) {
        PinRef tx = first(wiring_.uart.tx, "UART tx", false);
        PinRef rx = first(wiring_.uart.rx, "UART rx", true);
        if (tx || rx) {
            uart_ = std::make_unique<Uart>(tx, rx, wiring_.uart.baud, &shared_.uart);
            report_.push_back(strprintf("UART: %d baud", wiring_.uart.baud));
        }
    }

    for (size_t i = 0; i < m.ports().size(); ++i) {
        auto& p = m.ports()[i];
        if (p.dir == PortDir::In && !bound_inputs.count(static_cast<int>(i)))
            report_.push_back(std::string("input ") + p.name + " is not wired; tied to 0");
    }
}

void Sim::apply_inputs() {
    uint32_t seq = shared_.input_seq.load(std::memory_order_acquire);
    if (seq == seen_input_seq_) return;
    seen_input_seq_ = seq;
    uint64_t sw = shared_.switches.load(), bt = shared_.buttons.load();
    for (size_t i = 0; i < sw_pins_.size(); ++i)
        for (auto& p : sw_pins_[i]) p.set(i < 64 && ((sw >> i) & 1));
    for (size_t i = 0; i < btn_pins_.size(); ++i) {
        bool pressed = i < 64 && ((bt >> i) & 1);
        for (auto& p : btn_pins_[i]) p.set(pressed != btn_active_low_[i]);
    }
}

bool Sim::step() {
    uint64_t t = sched_.next_time();
    if (!sched_.advance_to(t)) return false;
    model_->set_time_ps(t);
    model_->eval();
    ++evals_;
    if (tracing_) model_->trace_dump(t);
    if (watch_.changed()) {
        if (vga_) vga_->on_change(t);
        if (leds_) leds_->on_change(t);
        if (seg_) seg_->on_change(t);
        if (uart_) uart_->on_change(t);
    }
    if (model_->got_finish()) shared_.finished = true;
    return true;
}

void Sim::schedule_input(uint64_t t_ps, bool is_button, int index, bool value) {
    if (index < 0 || index >= 64) return;
    timed_.push_back({t_ps, is_button, index, value});
    std::stable_sort(timed_.begin(), timed_.end(), [](const TimedInput& a, const TimedInput& b) { return a.t < b.t; });
}

void Sim::tick() {
    uint64_t t = sched_.now;
    while (!timed_.empty() && timed_.front().t <= t) {
        auto& ti = timed_.front();
        auto& word = ti.is_button ? shared_.buttons : shared_.switches;
        uint64_t m = 1ull << ti.index;
        word = ti.value ? (word.load() | m) : (word.load() & ~m);
        shared_.input_seq++;
        timed_.erase(timed_.begin());
    }
    // Inputs (switch/button changes from the UI): apply and settle combinational paths now.
    if (shared_.input_seq.load(std::memory_order_relaxed) != seen_input_seq_) {
        apply_inputs();
        model_->eval();
        if (watch_.changed()) {
            if (vga_) vga_->on_change(t);
            if (leds_) leds_->on_change(t);
            if (seg_) seg_->on_change(t);
            if (uart_) uart_->on_change(t);
        }
    }
    if (vga_) vga_->tick(t);
    if (uart_) uart_->tick(t, sched_);
    auto wall = Clock::now();
    const uint64_t window_ps = 16667ull * 1000 * 1000;  // 1/60 s
    if (t - win_start_ps_ >= window_ps ||
        (t > win_start_ps_ && wall - win_start_wall_ > std::chrono::milliseconds(100))) {
        if (leds_) leds_->window(t);
        if (seg_) seg_->window(t);
        win_start_ps_ = t;
        win_start_wall_ = wall;
    }
    int tr = shared_.trace_request.exchange(0);
    if (tr == 1 && !tracing_ && model_->trace_supported()) {
        std::string path = opt_.trace_path.empty() ? "vboard.fst" : opt_.trace_path;
        tracing_ = model_->trace_open(path.c_str());
        shared_.log_line(tracing_ ? "tracing to " + path : "could not open trace " + path);
    } else if (tr == 2 && tracing_) {
        model_->trace_close();
        tracing_ = false;
        shared_.log_line("trace closed");
    }
    shared_.tracing = tracing_;
    publish_stats(false);
}

void Sim::publish_stats(bool force) {
    auto wall = Clock::now();
    double dt = std::chrono::duration<double>(wall - stats_wall_).count();
    shared_.sim_ps.store(sched_.now, std::memory_order_relaxed);
    shared_.evals.store(evals_, std::memory_order_relaxed);
    if (vga_) shared_.vga_frames.store(vga_->frames(), std::memory_order_relaxed);
    if (!force && dt < 0.5) return;
    uint64_t edges = sched_.clocks.empty() ? 0 : sched_.clocks[0].rising_edges;
    if (dt > 0) {
        shared_.clock_mhz = static_cast<double>(edges - stats_edges_) / dt / 1e6;
        shared_.speed = static_cast<double>(sched_.now - stats_ps_) * 1e-12 / dt;
    }
    stats_wall_ = wall;
    stats_ps_ = sched_.now;
    stats_edges_ = edges;
}

void Sim::thread_main() {
    auto anchor_wall = Clock::now();
    uint64_t anchor_ps = sched_.now;
    bool was_running = false;
    while (!shared_.quit.load()) {
        if (shared_.restart.exchange(false)) {
            std::string err;
            if (!start(&err)) shared_.log_line("restart failed: " + err);
            else shared_.log_line("simulation restarted");
            was_running = false;
        }
        int sc = shared_.step_clocks.load(), sf = shared_.step_frames.load();
        bool paused = shared_.paused.load() || shared_.finished.load();
        if (paused && sc == 0 && sf == 0) {
            tick();
            was_running = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        if (!was_running) {
            anchor_wall = Clock::now();
            anchor_ps = sched_.now;
            was_running = true;
        }
        if (sc > 0 || sf > 0) {
            // Single step: one rising edge of the primary clock, or one VGA frame.
            if (sc > 0) {
                uint64_t target = sched_.clocks.empty() ? 0 : sched_.clocks[0].rising_edges + 1;
                while (!sched_.clocks.empty() && sched_.clocks[0].rising_edges < target)
                    if (!step()) break;
                shared_.step_clocks.fetch_sub(1);
            } else {
                uint64_t start_frames = vga_ ? vga_->frames() : 0;
                uint64_t limit = sched_.now + 100ull * 1000 * 1000 * 1000;  // at most 100 ms
                uint64_t n = 0;
                while (sched_.now < limit && !shared_.quit.load()) {
                    if (!step()) break;
                    if ((++n & 4095) == 0) tick();
                    if (vga_ ? vga_->frames() != start_frames : sched_.now >= start_frames + 16667ull * 1000000) break;
                }
                shared_.step_frames.fetch_sub(1);
            }
            tick();
            was_running = false;
            continue;
        }
        // Normal run: a slice of work, then housekeeping.
        uint64_t limit_ps = ~0ull;
        if (shared_.realtime.load()) {
            double wall = std::chrono::duration<double>(Clock::now() - anchor_wall).count();
            limit_ps = anchor_ps + static_cast<uint64_t>(wall * 1e12);
            const uint64_t max_lag = 100ull * 1000 * 1000 * 1000;  // don't build up more than 100 ms of debt
            if (limit_ps > sched_.now + max_lag) {
                anchor_wall = Clock::now();
                anchor_ps = sched_.now;
                limit_ps = sched_.now + max_lag;
            }
            if (sched_.now >= limit_ps) {
                tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
        } else {
            anchor_wall = Clock::now();
            anchor_ps = sched_.now;
        }
        bool idle = false;
        for (int i = 0; i < 4096 && sched_.now < limit_ps; ++i)
            if (!step()) {
                idle = true;
                break;
            }
        tick();
        if (idle) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

}  // namespace vb

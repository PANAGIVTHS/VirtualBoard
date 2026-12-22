#include "runtime/sim.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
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
    shared_.extra_out.resize(wiring_.extra.size());
    shared_.extra_dir.assign(wiring_.extra.size(), 0);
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
    ps2_.reset();
    extra_out_.reset();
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
            sched_.add_event({when, lk, true, g.scope + " LOCKED"});
        }
    }
    for (auto& c : sched_.clocks) c.reset();
    sched_.recompute();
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
    if (ps2_) ps2_->start(0);
    if (extra_out_) extra_out_->start(0);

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
    uses_time_ = model_->uses_time();
    if (const char* d = std::getenv("VBOARD_DEBUG_PORTS")) debug_ports_ = std::atol(d);
    for (auto& c : sched_.clocks) {
        c.exact_fall_skip = !c.targets.empty();
        for (auto& tg : c.targets) c.exact_fall_skip = c.exact_fall_skip && model_->can_skip_falling(tg.port);
    }
    // Opt-in: replaying falling edges is verified but not proven exact for logic that uses a
    // clock's level combinationally (e.g. `assign x = clk & en` with en changing later).
    edge_skip_ = opt_.fast_edges && model_->edge_skip_allowed() && model_->state_ptr();
    if (edge_skip_) {
        // Clocks with falling-edge logic never skip. Board clocks are matched by port name; any
        // negedge on an internal signal could be a derived clock, so clock-manager outputs
        // (which have no port) stay on full evals in that case.
        auto neg = split(model_->negedge_signals(), '\n');
        bool internal_neg = false;
        std::set<std::string> neg_ports;
        for (auto& n : neg) {
            if (n.empty()) continue;
            bool is_port = false;
            for (auto& p : model_->ports()) is_port |= n == p.name;
            if (is_port) neg_ports.insert(n);
            else internal_neg = true;
        }
        for (auto& c : sched_.clocks) {
            bool port_clock = false, neg_clock = false;
            for (auto& t : c.targets)
                if (t.port >= 0) {
                    port_clock = true;
                    neg_clock |= neg_ports.count(model_->ports()[static_cast<size_t>(t.port)].name) > 0;
                }
            if (neg_clock || (!port_clock && internal_neg)) c.skip = SimClock::Skip::No;
        }
    }
    skipped_ = 0;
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

    // PS/2 keyboard
    if (wiring_.ps2.present) {
        PinRef c = first(wiring_.ps2.clk, "PS/2 clock", true), d = first(wiring_.ps2.data, "PS/2 data", true);
        if (c && d) {
            ps2_ = std::make_unique<Ps2Keyboard>(c, d, &shared_.ps2);
            shared_.ps2_wired = true;
            report_.push_back("PS/2 keyboard: " + wiring_.ps2.clk[0].str() + " / " + wiring_.ps2.data[0].str());
        }
    }
    // Other pins: inputs become toggles, outputs indicators
    extra_in_pins_.assign(wiring_.extra.size(), PinRef{});
    if (!wiring_.extra.empty()) {
        std::vector<PinRef> outs(wiring_.extra.size());
        bool any_out = false;
        for (size_t i = 0; i < wiring_.extra.size(); ++i) {
            if (wiring_.extra[i].binds.empty()) continue;
            PinRef pr = resolve_pin(m, wiring_.extra[i].binds[0], nullptr);
            if (!pr) continue;
            if (m.ports()[static_cast<size_t>(pr.port)].dir == PortDir::Out) {
                outs[i] = pr;
                any_out = true;
                shared_.extra_dir[i] = 2;
            } else {
                extra_in_pins_[i] = pr;
                bound_inputs.insert(pr.port);
                shared_.extra_dir[i] = 1;
            }
        }
        if (any_out) extra_out_ = std::make_unique<Leds>(outs, &shared_.extra_out);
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
    uint64_t ex = shared_.extra_in.load();
    for (size_t i = 0; i < extra_in_pins_.size() && i < 64; ++i) extra_in_pins_[i].set((ex >> i) & 1);
}

// Falling-edge skipping. Most designs only use posedge, yet Verilator needs an eval() on every
// falling edge just to notice the clock went low (~40% of run time for a 100 MHz board clock).
// For the first falling edges of each clock we run eval() and record which bytes of the model
// state it changes; if that is the same constant write every time, later falling edges replay
// the write instead of calling eval(). Any variation disables skipping for that clock.
static constexpr int kCalibEdges = 64;

bool Sim::step() {
    uint64_t t = sched_.next_time();
    if (!sched_.advance_to(t)) return false;
    int lf = sched_.lone_falling;
    if (lf >= 0 && sched_.clocks[static_cast<size_t>(lf)].exact_fall_skip && !tracing_) {
        for (auto& tg : sched_.clocks[static_cast<size_t>(lf)].targets) model_->skip_falling(tg.port);
        ++skipped_;
        return true;
    }
    if (edge_skip_ && lf >= 0 && !tracing_) {
        SimClock& c = sched_.clocks[static_cast<size_t>(lf)];
        // Re-verify one in 1024 skipped edges with a real eval (falls through to calibration code).
        if (c.skip == SimClock::Skip::Yes && (++c.calib_count & 1023) == 0) c.skip = SimClock::Skip::Calibrating;
        if (c.skip == SimClock::Skip::Yes) {
            uint8_t* st = model_->state_ptr();
            for (auto& w : c.fall_writes) st[w.first] = w.second;
            ++skipped_;
            if (watch_.changed()) {
                if (vga_) vga_->on_change(t);
                if (leds_) leds_->on_change(t);
                if (seg_) seg_->on_change(t);
                if (uart_) uart_->on_change(t);
                if (extra_out_) extra_out_->on_change(t);
            }
            return true;
        }
        if (c.skip == SimClock::Skip::Calibrating) {
            uint8_t* st = model_->state_ptr();
            size_t n = model_->state_size();
            before_.assign(st, st + n);
            model_->set_time_ps(t);
            model_->eval();
            ++evals_;
            std::vector<std::pair<uint32_t, uint8_t>> w;
            for (size_t i = 0; i < n; ++i)
                if (st[i] != before_[i]) w.emplace_back(static_cast<uint32_t>(i), st[i]);
            bool recheck = c.calib_count >= kCalibEdges;
            if (c.calib_count == 0) c.fall_writes = std::move(w);
            else if (w != c.fall_writes && !recheck && ++c.calib_restarts <= 8) {
                // Start-up transients (reset release, first-cycle settling): start calibrating again.
                c.fall_writes = std::move(w);
                c.calib_count = 0;
            } else if (w != c.fall_writes) {
                c.skip = SimClock::Skip::No;
                if (std::getenv("VBOARD_DEBUG_SKIP")) {
                    std::fprintf(stderr, "%s: falling edge %d differs (%zu vs %zu bytes):", c.name.c_str(), c.calib_count,
                                 w.size(), c.fall_writes.size());
                    for (size_t i = 0; i < w.size() && i < 12; ++i) std::fprintf(stderr, " @%u=%02x", w[i].first, w[i].second);
                    std::fprintf(stderr, "\n");
                }
            }
            if (c.skip != SimClock::Skip::No && (recheck || ++c.calib_count >= kCalibEdges)) c.skip = SimClock::Skip::Yes;
            if (c.skip == SimClock::Skip::No) shared_.log_line(c.name + ": falling edges change design state; not skipping them");
            if (!recheck && c.skip == SimClock::Skip::Yes && std::getenv("VBOARD_DEBUG_SKIP"))
                std::fprintf(stderr, "%s: falling edge = %zu byte writes\n", c.name.c_str(), c.fall_writes.size());
            if (!recheck && c.skip != SimClock::Skip::Calibrating && opt_.verbose)
                shared_.log_line(c.name + strprintf(" (%zu bytes)", c.fall_writes.size()) + (c.skip == SimClock::Skip::Yes ? ": falling edges skipped"
                                                                            : ": falling edges need eval"));
            if (watch_.changed()) {
                if (vga_) vga_->on_change(t);
                if (leds_) leds_->on_change(t);
                if (seg_) seg_->on_change(t);
                if (uart_) uart_->on_change(t);
                if (extra_out_) extra_out_->on_change(t);
            }
            return true;
        }
    }
    if (uses_time_) model_->set_time_ps(t);
    model_->eval();
    ++evals_;
    if (tracing_) model_->trace_dump(t);
    if (debug_ports_ > 0) debug_print_ports(t);
    if (watch_.changed()) {
        if (vga_) vga_->on_change(t);
        if (leds_) leds_->on_change(t);
        if (seg_) seg_->on_change(t);
        if (uart_) uart_->on_change(t);
                if (extra_out_) extra_out_->on_change(t);
    }
    return true;
}

// VBOARD_DEBUG_PORTS=N: print every output port after the first N evals whose outputs changed.
void Sim::debug_print_ports(uint64_t t) {
    std::string line;
    for (auto& p : model_->ports()) {
        if (p.dir == PortDir::In) continue;
        uint64_t v = 0;
        std::memcpy(&v, p.data, std::min<size_t>(p.bytes, 8));
        if (p.width < 64) v &= (1ull << p.width) - 1;
        line += strprintf(" %s=%llx", p.name, static_cast<unsigned long long>(v));
    }
    if (line == debug_last_) return;
    debug_last_ = line;
    std::fprintf(stderr, "t=%.3fus%s\n", t / 1e6, line.c_str());
    --debug_ports_;
}

void Sim::close_windows() {
    uint64_t t = sched_.now;
    if (t <= win_start_ps_) return;
    if (leds_) leds_->window(t);
    if (seg_) seg_->window(t);
    if (extra_out_) extra_out_->window(t);
    win_start_ps_ = t;
    win_start_wall_ = std::chrono::steady_clock::now();
}

void Sim::schedule_input(uint64_t t_ps, int kind, int index, bool value) {
    if (index < 0 || index >= 64) return;
    timed_.push_back({t_ps, kind, index, value});
    std::stable_sort(timed_.begin(), timed_.end(), [](const TimedInput& a, const TimedInput& b) { return a.t < b.t; });
}

void Sim::tick() {
    uint64_t t = sched_.now;
    if (model_->got_finish()) shared_.finished = true;
    while (!timed_.empty() && timed_.front().t <= t) {
        auto& ti = timed_.front();
        auto& word = ti.kind == 1 ? shared_.buttons : ti.kind == 2 ? shared_.extra_in : shared_.switches;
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
                if (extra_out_) extra_out_->on_change(t);
        }
    }
    if (vga_) vga_->tick(t);
    if (uart_) uart_->tick(t, sched_);
    if (ps2_) ps2_->tick(t, sched_);
    auto wall = Clock::now();
    const uint64_t window_ps = 16667ull * 1000 * 1000;  // 1/60 s
    // Interactive runs also close a window after 100 ms of wall time so slow designs still update
    // the UI; headless runs use simulated time only so their output doesn't depend on host speed.
    if (t - win_start_ps_ >= window_ps ||
        (!opt_.deterministic && t > win_start_ps_ && wall - win_start_wall_ > std::chrono::milliseconds(100))) {
        if (leds_) leds_->window(t);
        if (seg_) seg_->window(t);
        if (extra_out_) extra_out_->window(t);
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
    shared_.skipped.store(skipped_, std::memory_order_relaxed);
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

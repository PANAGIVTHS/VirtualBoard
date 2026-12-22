// The simulation: model + clock scheduler + peripherals, driven from one thread.
// The UI talks to it only through SimShared (atomics, small mutex-protected queues).
#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "periph/io.h"
#include "periph/vga.h"
#include "runtime/model.h"
#include "runtime/pins.h"
#include "runtime/scheduler.h"
#include "wiring/wiring.h"

namespace vb {

struct SimShared {
    FrameExchange frames;
    LevelArray leds;
    LevelArray seg;  // digits * 8
    UartChannel uart;
    UartChannel ps2;       // scan-code bytes for the PS/2 keyboard
    LevelArray extra_out;  // "Other pins" driven by the design
    std::atomic<uint64_t> extra_in{0};  // "Other pins" driven by the user (bit i = extra i)
    std::vector<int> extra_dir;         // per extra pin: 0 unconnected, 1 design input, 2 design output
    bool ps2_wired = false;

    // inputs (bit i = switch/button i)
    std::atomic<uint64_t> switches{0};
    std::atomic<uint64_t> buttons{0};
    std::atomic<uint32_t> input_seq{0};

    // run control
    std::atomic<bool> paused{false};
    std::atomic<bool> realtime{true};
    std::atomic<bool> quit{false};
    std::atomic<bool> restart{false};
    std::atomic<int> step_clocks{0};
    std::atomic<int> step_frames{0};
    std::atomic<int> trace_request{0};  // 1 = start, 2 = stop

    // stats
    std::atomic<uint64_t> sim_ps{0};
    std::atomic<uint64_t> evals{0};
    std::atomic<uint64_t> skipped{0};  // falling edges replayed without eval()
    std::atomic<double> clock_mhz{0};    // simulated frequency of the primary clock
    std::atomic<double> speed{0};        // simulated seconds per wall second
    std::atomic<uint64_t> vga_frames{0};
    std::atomic<bool> finished{false};   // $finish reached
    std::atomic<bool> tracing{false};

    std::mutex log_mu;
    std::vector<std::string> log;
    void log_line(const std::string& s);
};

struct SimOptions {
    bool realtime = true;
    std::string trace_path;
    bool verbose = false;
    bool fast_edges = false;  // replay no-op falling edges instead of eval() (opt-in, see sim.cpp)
    bool deterministic = false;  // headless: brightness windows follow simulated time only
};

class Sim {
public:
    Sim(ModelFactory factory, Wiring wiring, SimOptions opt);
    ~Sim();

    // (Re)create the model and bind everything. Safe to call again for a restart.
    bool start(std::string* err);

    // Run on the sim thread until shared().quit.
    void thread_main();

    // Headless: run until `frames` VGA frames were captured or the simulated time limit passed.
    // Calls on_frame for each Ok frame. Returns the number of frames captured.
    template <class F>
    uint64_t run_frames(uint64_t frames, uint64_t limit_ps, F on_frame);

    // Advance one time slot (all edges at the next instant, then eval). False when idle.
    bool step();
    void tick();  // periodic peripheral housekeeping
    void apply_inputs();
    // Close the LED / 7-segment brightness windows now (deterministic end-of-run readout).
    void close_windows();

    // Headless scripting: change a switch / button at a simulated time (applied in tick()).
    // kind: 0 switch, 1 button, 2 "other pin" input
    void schedule_input(uint64_t t_ps, int kind, int index, bool value);

    SimShared& shared() { return shared_; }
    const Wiring& wiring() const { return wiring_; }
    uint64_t now() const { return sched_.now; }
    const std::vector<SimClock>& clocks() const { return sched_.clocks; }
    VgaMonitor* vga() { return vga_.get(); }
    Leds* leds() { return leds_.get(); }
    Leds* extra_outputs() { return extra_out_.get(); }
    std::vector<std::string> port_report() const;

private:
    void bind_all();
    void publish_stats(bool force);

    ModelFactory factory_;
    Wiring wiring_;
    SimOptions opt_;
    SimShared shared_;

    std::unique_ptr<Model> model_;
    Scheduler sched_;
    OutputWatch watch_;
    std::unique_ptr<VgaMonitor> vga_;
    std::unique_ptr<Leds> leds_;
    std::unique_ptr<SevenSeg> seg_;
    std::unique_ptr<Uart> uart_;
    std::unique_ptr<Ps2Keyboard> ps2_;
    std::unique_ptr<Leds> extra_out_;
    std::vector<PinRef> extra_in_pins_;
    std::vector<std::vector<PinRef>> sw_pins_, btn_pins_;
    std::vector<bool> btn_active_low_;
    std::vector<std::string> report_;
    uint32_t seen_input_seq_ = ~0u;
    struct TimedInput {
        uint64_t t;
        int kind;
        int index;
        bool value;
    };
    std::vector<TimedInput> timed_;
    bool tracing_ = false;

    // housekeeping
    uint64_t win_start_ps_ = 0;
    std::chrono::steady_clock::time_point win_start_wall_;
    std::chrono::steady_clock::time_point stats_wall_;
    uint64_t stats_ps_ = 0, stats_edges_ = 0;
    uint64_t evals_ = 0;
    uint64_t skipped_ = 0;
    bool edge_skip_ = false;
    bool uses_time_ = true;
    long debug_ports_ = 0;
    std::string debug_last_;
    void debug_print_ports(uint64_t t);
    std::vector<uint8_t> before_;
};

template <class F>
uint64_t Sim::run_frames(uint64_t frames, uint64_t limit_ps, F on_frame) {
    uint64_t got = 0;
    uint64_t last_seq = vga_ ? vga_->frames() : 0;
    uint64_t n = 0;
    while (got < frames && sched_.now < limit_ps && !shared_.finished.load()) {
        if (!step()) break;
        if ((++n & 1023) == 0) tick();
        if (vga_ && vga_->frames() != last_seq) {
            last_seq = vga_->frames();
            ++got;
            on_frame(vga_->current());
        }
    }
    tick();
    return got;
}

}  // namespace vb

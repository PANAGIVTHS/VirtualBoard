// main() of every simulator binary: argument parsing, headless mode, or the interactive UI.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "common/util.h"
#include "runtime/model.h"
#include "runtime/sim.h"
#include "ui/png.h"
#include "ui/ui.h"

namespace vb {

static void usage() {
    std::fprintf(stderr,
                 "usage: vsim --wiring FILE [options]\n"
                 "  --headless            no window\n"
                 "  --frames N            (headless) stop after N VGA frames\n"
                 "  --time-ms T           (headless) simulated time limit in ms\n"
                 "  --dump-frames DIR     (headless) save each frame as PNG\n"
                 "  --set NAME=V          set a switch (SW0=1) or hold a button (BTNC=1) at start\n"
                 "  --at MS:NAME=V        (headless) change a switch/button at a simulated time in ms\n"
                 "  --uart-send TEXT      send TEXT to the design's UART RX (\\n and \\r escapes)\n"
                 "  --fast | --realtime   run as fast as possible / throttle to wall clock\n"
                 "  --trace FILE          FST waveform (needs a build with tracing)\n"
                 "  --state FILE          remember switch positions in FILE\n"
                 "  --title TEXT          window title\n"
                 "  --verbose\n"
                 "This binary is normally started by `vboard run`.\n");
}

// Find a switch or button by name (case-insensitive; also SWn / BTNn).
static bool find_input(const Wiring& w, const std::string& name, bool& is_button, int& index) {
    for (size_t i = 0; i < w.switches.size() && i < 64; ++i)
        if (iequals(w.switches[i].name, name) || iequals("sw" + std::to_string(i), name)) {
            is_button = false;
            index = static_cast<int>(i);
            return true;
        }
    for (size_t i = 0; i < w.buttons.size() && i < 64; ++i)
        if (iequals(w.buttons[i].name, name) || iequals("btn" + std::to_string(i), name)) {
            is_button = true;
            index = static_cast<int>(i);
            return true;
        }
    return false;
}

// "NAME=V" (V defaults to 1)
static bool parse_set(const Wiring& w, const std::string& kv, bool& is_button, int& index, bool& value) {
    auto eq = kv.find('=');
    std::string name = trim(eq == std::string::npos ? kv : kv.substr(0, eq));
    std::string v = eq == std::string::npos ? "1" : lower(trim(kv.substr(eq + 1)));
    value = !(v == "0" || v == "off" || v == "false");
    return find_input(w, name, is_button, index);
}

// Apply NAME=V to the switch/button bit masks.
static bool apply_set(const Wiring& w, const std::string& kv, uint64_t& sw, uint64_t& bt) {
    bool is_button, value;
    int i;
    if (!parse_set(w, kv, is_button, i, value)) return false;
    uint64_t& word = is_button ? bt : sw;
    word = value ? (word | (1ull << i)) : (word & ~(1ull << i));
    return true;
}

static uint64_t load_switch_state(const std::string& path, const Wiring& w) {
    uint64_t sw = 0, bt = 0;
    if (path.empty()) return 0;
    if (auto t = read_file(path))
        for (auto& line : split(*t, '\n'))
            if (!trim(line).empty()) apply_set(w, trim(line), sw, bt);
    return sw;
}

static void save_switch_state(const std::string& path, const Wiring& w, uint64_t sw) {
    if (path.empty()) return;
    std::string s;
    for (size_t i = 0; i < w.switches.size() && i < 64; ++i)
        s += w.switches[i].name + "=" + std::to_string((sw >> i) & 1) + "\n";
    write_file(path, s);
}

int sim_main(int argc, char** argv, ModelFactory make_model) {
    std::string wiring_path, dump_dir, state_path, title = "vboard", screenshot;
    int ui_frames = 0;
    std::vector<std::string> sets, ats, uart_send;
    bool headless = false, verbose = false;
    long frames = 0;
    double time_ms = -1;
    SimOptions opt;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "vsim: %s needs a value\n", a.c_str());
                std::exit(1);
            }
            return argv[++i];
        };
        if (a == "--wiring") wiring_path = next();
        else if (a == "--headless") headless = true;
        else if (a == "--frames") frames = std::atol(next().c_str());
        else if (a == "--time-ms") time_ms = std::atof(next().c_str());
        else if (a == "--dump-frames") dump_dir = next();
        else if (a == "--set") sets.push_back(next());
        else if (a == "--at") ats.push_back(next());
        else if (a == "--uart-send") uart_send.push_back(next());
        else if (a == "--fast") opt.realtime = false;
        else if (a == "--realtime") opt.realtime = true;
        else if (a == "--trace") opt.trace_path = next();
        else if (a == "--state") state_path = next();
        else if (a == "--title") title = next();
        else if (a == "--verbose" || a == "-v") verbose = true;
        else if (a == "--ui-frames") ui_frames = std::atoi(next().c_str());  // testing
        else if (a == "--screenshot") screenshot = next();                   // testing
        else if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else if (starts_with(a, "+")) {
            // plusargs are left for the design ($test$plusargs); Verilator reads them itself
        } else {
            std::fprintf(stderr, "vsim: unknown option %s\n", a.c_str());
            usage();
            return 1;
        }
    }
    opt.verbose = verbose;
    if (wiring_path.empty()) {
        usage();
        return 1;
    }
    auto text = read_file(wiring_path);
    std::string err;
    std::optional<Wiring> wiring = text ? Wiring::from_toml(*text, &err) : std::nullopt;
    if (!wiring) {
        error("cannot load wiring %s: %s", wiring_path.c_str(), err.c_str());
        return 1;
    }

    uint64_t sw = headless ? 0 : load_switch_state(state_path, *wiring), bt = 0;
    for (auto& s : sets)
        if (!apply_set(*wiring, s, sw, bt)) warn("--set %s: no switch or button with that name", s.c_str());

    Sim sim(make_model, *wiring, opt);
    sim.shared().switches = sw;
    sim.shared().buttons = bt;
    sim.shared().input_seq++;
    for (auto& a : ats) {
        auto colon = a.find(':');
        bool is_button, value;
        int idx;
        if (colon == std::string::npos || !parse_set(*wiring, a.substr(colon + 1), is_button, idx, value)) {
            warn("--at %s: expected MS:NAME=V with a known switch or button", a.c_str());
            continue;
        }
        double ms = std::atof(a.substr(0, colon).c_str());
        sim.schedule_input(static_cast<uint64_t>(ms * 1e9), is_button, idx, value);
    }
    for (auto& u : uart_send) {
        std::string t;
        for (size_t i = 0; i < u.size(); ++i) {
            if (u[i] == '\\' && i + 1 < u.size()) {
                char c = u[++i];
                t += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c;
            } else {
                t += u[i];
            }
        }
        sim.shared().uart.push_rx_text(t);
    }
    if (!sim.start(&err)) {
        error("%s", err.c_str());
        return 1;
    }
    for (auto& line : sim.port_report())
        if (verbose || starts_with(line, "warning")) info("%s", line.c_str());

    if (!headless) {
        UiOptions uo;
        uo.title = title;
        uo.quit_after_frames = ui_frames;
        uo.screenshot = screenshot;
        int rc = run_ui(sim, uo);
        save_switch_state(state_path, *wiring, sim.shared().switches.load());
        return rc;
    }

    // ---------------- headless
    if (time_ms < 0) time_ms = frames > 0 ? 5000 : 100;
    uint64_t limit = static_cast<uint64_t>(time_ms * 1e9);
    if (!dump_dir.empty()) {
        std::error_code ec;
        fs::create_directories(dump_dir, ec);
    }
    auto t0 = std::chrono::steady_clock::now();
    uint64_t got = 0;
    if (frames > 0) {
        got = sim.run_frames(static_cast<uint64_t>(frames), limit, [&](const Frame& f) {
            std::string png;
            if (!dump_dir.empty()) {
                png = strprintf("%s/frame_%04llu.png", dump_dir.c_str(), static_cast<unsigned long long>(f.seq));
                if (!write_png(png, f)) warn("cannot write %s", png.c_str());
            }
            std::printf("frame %llu: %s  H %.3f kHz  V %.3f Hz  t=%.3f ms%s%s\n",
                        static_cast<unsigned long long>(f.seq), f.mode.c_str(), f.hfreq / 1e3, f.vfreq,
                        f.sim_ps / 1e9, png.empty() ? "" : "  -> ", png.c_str());
            std::fflush(stdout);
        });
    } else {
        sim.run_frames(0, limit, [](const Frame&) {});
        uint64_t n = 0;
        while (sim.now() < limit && !sim.shared().finished) {
            if (!sim.step()) break;
            if ((++n & 1023) == 0) sim.tick();
        }
        sim.tick();
    }
    double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    // Summary of the other peripherals
    auto& sh = sim.shared();
    if (sim.leds()) {
        auto lv = sim.leds()->levels();
        std::string s;
        for (size_t i = lv.size(); i-- > 0;) s += lv[i] ? '1' : '0';
        std::printf("leds (msb..lsb): %s\n", s.c_str());
    }
    if (sh.seg.size()) {
        // Decode each digit's lit segments (a..g) to a character
        static const struct {
            uint8_t segs;
            char c;
        } font[] = {{0x3F, '0'}, {0x06, '1'}, {0x5B, '2'}, {0x4F, '3'}, {0x66, '4'}, {0x6D, '5'}, {0x7D, '6'},
                    {0x07, '7'}, {0x7F, '8'}, {0x6F, '9'}, {0x77, 'A'}, {0x7C, 'b'}, {0x39, 'C'}, {0x5E, 'd'},
                    {0x79, 'E'}, {0x71, 'F'}, {0x40, '-'}, {0x00, ' '}, {0x76, 'H'}, {0x38, 'L'}, {0x73, 'P'},
                    {0x3E, 'U'}, {0x7D, '6'}, {0x6F, '9'}, {0x27, '7'}};
        std::string s;
        for (size_t d = sh.seg.size() / 8; d-- > 0;) {
            uint8_t m = 0;
            for (int k = 0; k < 7; ++k)
                if (sh.seg.get(d * 8 + static_cast<size_t>(k)) > 0.5f) m |= static_cast<uint8_t>(1 << k);
            char c = '?';
            for (auto& f : font)
                if (f.segs == m) {
                    c = f.c;
                    break;
                }
            s += c;
            if (sh.seg.get(d * 8 + 7) > 0.5f) s += '.';
        }
        std::printf("7seg: [%s]\n", s.c_str());
    }
    std::string uart = sh.uart.take_from_fpga();
    if (!uart.empty()) {
        std::string esc;
        for (char c : uart) esc += c == '\n' ? std::string("\\n") : c == '\r' ? std::string("\\r") : std::string(1, c);
        std::printf("uart: %s\n", esc.c_str());
    }
    std::printf("simulated %.3f ms in %.2f s (%.3gx real time, %llu evals)\n", sim.now() / 1e9, wall,
                sim.now() * 1e-12 / (wall > 0 ? wall : 1), static_cast<unsigned long long>(sh.evals.load()));
    if (sh.finished) std::printf("$finish reached\n");
    if (frames > 0 && got < static_cast<uint64_t>(frames)) {
        Frame f;
        sh.frames.take(f);
        const char* st = f.status == Frame::NoSignal ? "NO SIGNAL" : f.status == Frame::OutOfRange ? "OUT OF RANGE" : "ok";
        std::fprintf(stderr, "vboard: only %llu of %ld frames within %.0f ms simulated (monitor: %s",
                     static_cast<unsigned long long>(got), frames, time_ms, st);
        if (f.status == Frame::OutOfRange)
            std::fprintf(stderr, ", H %.3f kHz, %d lines", f.hfreq / 1e3, f.lines);
        std::fprintf(stderr, ")\n");
        return 2;
    }
    return 0;
}

}  // namespace vb

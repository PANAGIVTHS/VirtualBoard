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
                 "  --ps2-type KEYS       type on the PS/2 keyboard, e.g. 'abc{up}{enter}'\n"
                 "  --fast | --realtime   run as fast as possible / throttle to wall clock\n"
                 "  --fast-edges          skip no-op falling-edge evals (faster; verified, not proven exact)\n"
                 "  --trace FILE          FST waveform (needs a build with tracing)\n"
                 "  --state FILE          remember switch positions in FILE\n"
                 "  --title TEXT          window title\n"
                 "  --verbose\n"
                 "This binary is normally started by `vboard run`.\n");
}

// Find a switch, button or "other pin" by name (case-insensitive; also SWn / BTNn / port[bit]).
// kind: 0 switch, 1 button, 2 other pin.
static bool find_input(const Wiring& w, const std::string& name, int& kind, int& index) {
    for (size_t i = 0; i < w.switches.size() && i < 64; ++i)
        if (iequals(w.switches[i].name, name) || iequals("sw" + std::to_string(i), name)) {
            kind = 0;
            index = static_cast<int>(i);
            return true;
        }
    for (size_t i = 0; i < w.buttons.size() && i < 64; ++i)
        if (iequals(w.buttons[i].name, name) || iequals("btn" + std::to_string(i), name)) {
            kind = 1;
            index = static_cast<int>(i);
            return true;
        }
    for (size_t i = 0; i < w.extra.size() && i < 64; ++i)
        if (iequals(w.extra[i].name, name) || (!w.extra[i].binds.empty() && w.extra[i].binds[0].bit == 0 &&
                                               iequals(w.extra[i].binds[0].port, name))) {
            kind = 2;
            index = static_cast<int>(i);
            return true;
        }
    return false;
}

// "NAME=V" (V defaults to 1)
static bool parse_set(const Wiring& w, const std::string& kv, int& kind, int& index, bool& value) {
    auto eq = kv.find('=');
    std::string name = trim(eq == std::string::npos ? kv : kv.substr(0, eq));
    std::string v = eq == std::string::npos ? "1" : lower(trim(kv.substr(eq + 1)));
    value = !(v == "0" || v == "off" || v == "false");
    return find_input(w, name, kind, index);
}

// Apply NAME=V to the bit masks.
static bool apply_set(const Wiring& w, const std::string& kv, uint64_t& sw, uint64_t& bt, uint64_t& ex) {
    int kind, i;
    bool value;
    if (!parse_set(w, kv, kind, i, value)) return false;
    uint64_t& word = kind == 1 ? bt : kind == 2 ? ex : sw;
    word = value ? (word | (1ull << i)) : (word & ~(1ull << i));
    return true;
}

// Turn "abc{up}{enter}" into PS/2 make/break bytes.
static std::string ps2_bytes(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        std::string key;
        if (text[i] == '{') {
            auto e = text.find('}', i);
            if (e == std::string::npos) break;
            key = text.substr(i + 1, e - i - 1);
            i = e;
        } else if (text[i] == '\\n') {
            key = "enter";
        } else if (text[i] == ' ') {
            key = "space";
        } else {
            key = std::string(1, text[i]);
        }
        auto mk = ps2_make_code(key), br = ps2_break_code(key);
        if (mk.empty()) {
            warn("--ps2-type: no scan code for '%s'", key.c_str());
            continue;
        }
        for (auto b : mk) out += static_cast<char>(b);
        for (auto b : br) out += static_cast<char>(b);
    }
    return out;
}

static uint64_t load_switch_state(const std::string& path, const Wiring& w) {
    uint64_t sw = 0, bt = 0, ex = 0;
    if (path.empty()) return 0;
    if (auto t = read_file(path))
        for (auto& line : split(*t, '\n'))
            if (!trim(line).empty()) apply_set(w, trim(line), sw, bt, ex);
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
    std::vector<std::string> sets, ats, uart_send, ps2_type;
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
        else if (a == "--ps2-type") ps2_type.push_back(next());
        else if (a == "--fast") opt.realtime = false;
        else if (a == "--fast-edges") opt.fast_edges = true;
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
    opt.deterministic = headless;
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

    uint64_t sw = headless ? 0 : load_switch_state(state_path, *wiring), bt = 0, ex = 0;
    for (auto& s : sets)
        if (!apply_set(*wiring, s, sw, bt, ex)) warn("--set %s: no switch, button or pin with that name", s.c_str());

    Sim sim(make_model, *wiring, opt);
    sim.shared().switches = sw;
    sim.shared().buttons = bt;
    sim.shared().extra_in = ex;
    for (auto& k : ps2_type) sim.shared().ps2.push_rx_text(ps2_bytes(k));
    sim.shared().input_seq++;
    for (auto& a : ats) {
        auto colon = a.find(':');
        bool value;
        int kind, idx;
        if (colon == std::string::npos || !parse_set(*wiring, a.substr(colon + 1), kind, idx, value)) {
            warn("--at %s: expected MS:NAME=V with a known switch or button", a.c_str());
            continue;
        }
        double ms = std::atof(a.substr(0, colon).c_str());
        sim.schedule_input(static_cast<uint64_t>(ms * 1e9), kind, idx, value);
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

    // Summary of the other peripherals (independent of host speed)
    sim.close_windows();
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
            std::string c;
            for (auto& f : font)
                if (f.segs == m) {
                    c = std::string(1, f.c);
                    break;
                }
            if (c.empty()) {  // not a hex digit: list the lit segments, e.g. {abfg}
                c = "{";
                for (int k = 0; k < 7; ++k)
                    if (m & (1 << k)) c += static_cast<char>('a' + k);
                c += "}";
            }
            s += c;
            if (sh.seg.get(d * 8 + 7) > 0.5f) s += '.';
        }
        std::printf("7seg: [%s]\n", s.c_str());
    }
    if (auto* ex = sim.extra_outputs()) {
        auto lv = ex->levels();
        std::string s;
        for (size_t i = 0; i < lv.size() && i < sim.wiring().extra.size(); ++i)
            if (sh.extra_dir[i] == 2) s += " " + sim.wiring().extra[i].name + "=" + (lv[i] ? "1" : "0");
        if (!s.empty()) std::printf("other pins:%s\n", s.c_str());
    }
    std::string uart = sh.uart.take_from_fpga();
    if (!uart.empty()) {
        std::string esc;
        for (char c : uart) esc += c == '\n' ? std::string("\\n") : c == '\r' ? std::string("\\r") : std::string(1, c);
        std::printf("uart: %s\n", esc.c_str());
    }
    std::printf("simulated %.3f ms in %.2f s (%.3gx real time, %llu evals, %llu edges skipped)\n", sim.now() / 1e9,
                wall, sim.now() * 1e-12 / (wall > 0 ? wall : 1), static_cast<unsigned long long>(sh.evals.load()),
                static_cast<unsigned long long>(sh.skipped.load()));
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

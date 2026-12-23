// vboard command line: run / check / boards.
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "common/util.h"
#include "gen/build.h"
#include "gen/project.h"
#include "vboard_config.h"
#include "wiring/board.h"
#include "wiring/resolve.h"

using namespace vb;

namespace {

void usage() {
    std::printf(
        "vboard %s - run an FPGA design on a virtual board\n\n"
        "usage:\n"
        "  vboard run <project-dir> [--board NAME] [--top MODULE] [--realtime | --fast] [--trace out.fst]\n"
        "  vboard run <project-dir> --headless --frames N [--dump-frames DIR] [--time-ms T]\n"
        "  vboard check <project-dir> [--board NAME] [--top MODULE]\n"
        "  vboard boards\n\n"
        "run options:\n"
        "  --set NAME=V       initial switch position / held button (e.g. --set SW0=1)\n"
        "  --at MS:NAME=V     (headless) change an input at a simulated time, e.g. --at 2:BTNC=0\n"
        "  --uart-send TEXT   type TEXT into the UART (\\n, \\r escapes)\n"
        "  --ps2-type KEYS    type on the PS/2 keyboard, e.g. 'w{up}{enter}'\n"
        "  --time-ms T        (headless) simulated time limit\n"
        "  --cxxrtl           EXPERIMENTAL: compile with Yosys CXXRTL instead of Verilator (often several\n"
        "                     times faster; needs yosys + yosys-config; less battle-tested)\n"
        "  --fast-edges       ~1.3x faster: replay falling edges that only touch bookkeeping\n"
        "                     (verified at runtime, not proven exact; off by default)\n"
        "  -v, --verbose      more output\n",
        VBOARD_VERSION);
}

struct Args {
    std::string cmd, dir, board, top, trace, dump, frames, time_ms;
    std::vector<std::string> sets, ats, uart_send, ps2_type;
    bool headless = false, fast = false, realtime = false, verbose = false, fast_edges = false,
         cxxrtl = false;
};

bool parse_args(int argc, char** argv, Args& a) {
    if (argc < 2) return false;
    a.cmd = argv[1];
    for (int i = 2; i < argc; ++i) {
        std::string s = argv[i];
        auto val = [&]() -> std::string {
            if (i + 1 >= argc) {
                error("%s needs a value", s.c_str());
                std::exit(1);
            }
            return argv[++i];
        };
        if (s == "--board" || s == "-b") a.board = val();
        else if (s == "--top") a.top = val();
        else if (s == "--trace") a.trace = val();
        else if (s == "--headless") a.headless = true;
        else if (s == "--frames") a.frames = val();
        else if (s == "--time-ms") a.time_ms = val();
        else if (s == "--dump-frames") a.dump = val();
        else if (s == "--set") a.sets.push_back(val());
        else if (s == "--at") a.ats.push_back(val());
        else if (s == "--uart-send") a.uart_send.push_back(val());
        else if (s == "--ps2-type") a.ps2_type.push_back(val());
        else if (s == "--fast") a.fast = true;
        else if (s == "--fast-edges") a.fast_edges = true;
        else if (s == "--cxxrtl") a.cxxrtl = true;
        else if (s == "--realtime") a.realtime = true;
        else if (s == "-v" || s == "--verbose") a.verbose = true;
        else if (s == "-h" || s == "--help") return false;
        else if (!s.empty() && s[0] == '-') {
            error("unknown option %s", s.c_str());
            return false;
        } else if (a.dir.empty()) a.dir = s;
        else {
            error("unexpected argument %s", s.c_str());
            return false;
        }
    }
    return true;
}

int cmd_boards(const Paths& paths) {
    std::vector<fs::path> files;
    std::set<std::string> seen;
    std::error_code ec;
    for (auto& d : board_search_path(paths, fs::current_path(ec)))
        for (auto& f : list_board_files(d))
            if (seen.insert(f.stem().string()).second) files.push_back(f);
    if (files.empty()) {
        error("no board presets in %s", paths.boards_dir.string().c_str());
        return 1;
    }
    for (auto& f : files) {
        std::string err;
        auto b = Board::load(f, &err);
        if (!b) {
            warn("%s", err.c_str());
            continue;
        }
        std::string per;
        if (b->vga.present) per += strprintf(" VGA %zu/%zu/%zu", b->vga.red.size(), b->vga.green.size(), b->vga.blue.size());
        if (!b->switches.empty()) per += strprintf(", %zu switches", b->switches.size());
        if (!b->buttons.empty()) per += strprintf(", %zu buttons", b->buttons.size());
        if (!b->leds.empty()) per += strprintf(", %zu LEDs", b->leds.size());
        if (b->sevenseg.present) per += strprintf(", %zu-digit 7-seg", b->sevenseg.anodes.size());
        if (b->uart.present) per += ", UART";
        std::printf("%-12s %-28s %-18s%s\n", f.stem().string().c_str(), b->title.c_str(), b->part.c_str(), per.c_str());
    }
    return 0;
}

std::optional<Board> pick_board(const Paths& paths, const Project& proj, const std::string& requested, std::string* how) {
    std::string name = !requested.empty() ? requested : proj.cfg.board;
    std::string err;
    auto board_dirs = board_search_path(paths, proj.root);
    if (!name.empty()) {
        fs::path f = name;
        if (f.extension() != ".toml" || !fs::exists(f)) {
            f = paths.boards_dir / (name + ".toml");
            for (auto& d : board_dirs)
                if (fs::exists(d / (name + ".toml"))) {
                    f = d / (name + ".toml");
                    break;
                }
        }
        auto b = Board::load(f, &err);
        if (!b) {
            std::string list;
            for (auto& d : board_dirs)
                for (auto& x : list_board_files(d)) list += " " + x.stem().string();
            error("unknown board '%s' (available:%s)", name.c_str(), list.c_str());
            return std::nullopt;
        }
        *how = requested.empty() ? "vboard.toml" : "--board";
        return b;
    }
    // Guess from the XDC pins
    std::optional<Board> best;
    int best_score = 0;
    bool tie = false;
    std::vector<fs::path> board_files;
    std::set<std::string> seen;
    for (auto& d : board_dirs)
        for (auto& f : list_board_files(d))
            if (seen.insert(f.stem().string()).second) board_files.push_back(f);
    for (auto& f : board_files) {
        auto b = Board::load(f, &err);
        if (!b) continue;
        int s = board_match_score(*b, proj.xdc);
        if (s > best_score) {
            best_score = s;
            best = b;
            tie = false;
        } else if (s == best_score && s > 0) {
            tie = true;
        }
    }
    if (!best || tie) {
        error("cannot tell which board this project is for; pass --board (see `vboard boards`)");
        return std::nullopt;
    }
    *how = strprintf("guessed from the XDC (%d of %zu pins match)", best_score, proj.xdc.pins.size());
    return best;
}

struct Prepared {
    Project proj;
    Board board;
    ResolveResult wiring;
    std::set<std::string> missing;  // modules with neither a source nor a stand-in
    std::set<std::string> standins;
    std::map<std::string, fs::path> addon_standins;  // stand-ins from add-on folders
};

std::optional<Prepared> prepare(const Paths& paths, const Args& a, bool print) {
    std::string err;
    auto proj = discover_project(a.dir.empty() ? "." : a.dir, a.top, &err);
    if (!proj) {
        error("%s", err.c_str());
        return std::nullopt;
    }
    std::string how;
    auto board = pick_board(paths, *proj, a.board, &how);
    if (!board) return std::nullopt;
    Prepared p{*proj, *board, resolve_wiring(*board, proj->xdc, proj->cfg.wire), {}, {}};
    if (!proj->cfg.vga_mode.empty()) p.wiring.wiring.vga.mode = proj->cfg.vga_mode;
    auto prim_dirs = primitive_search_path(paths, p.proj);
    {
        std::set<std::string> standins;
        for (auto& m : proj->db.undefined_from(proj->top))
            if (!find_standin(prim_dirs, m).empty()) standins.insert(m);
        resolve_missing_modules(p.proj, standins);
    }
    for (auto& m : p.proj.db.undefined_from(p.proj.top)) {
        fs::path f = find_standin(prim_dirs, m);
        if (f.empty()) {
            p.missing.insert(m);
            continue;
        }
        p.standins.insert(m);
        if (f.parent_path() != fs::weakly_canonical(paths.primitives_dir)) p.addon_standins[m] = f;
    }
    if (print) {
        info("project %s", proj->root.string().c_str());
        for (auto& n : p.proj.notes) info("note: %s", n.c_str());
        info("board   %s (%s)", board->name.c_str(), how.c_str());
        info("top     %s (%s)", proj->top.c_str(), proj->top_reason.c_str());
    }
    return p;
}

void print_warnings(const Prepared& p) {
    for (auto& w : p.proj.warnings) warn("%s", w.c_str());
    for (auto& w : p.proj.xdc.warnings) warn("%s", w.c_str());
    for (auto& n : p.proj.xdc.reassignment_notes()) info("note: %s", n.c_str());
    for (auto& w : p.wiring.warnings) warn("%s", w.c_str());
    for (auto& n : p.wiring.notes)
        if (n.find("Other pins") != std::string::npos) info("note: %s", n.c_str());
    for (auto& [m, f] : p.addon_standins) info("note: %s comes from add-on %s", m.c_str(), f.string().c_str());
    for (auto& m : p.missing)
        warn("module %s is not in the sources and has no stand-in. If it is vendor IP or a primitive, add a "
             "behavioural model as %s/vboard/primitives/%s.sv (this project) or %s/primitives/%s.sv (all "
             "projects)",
             m.c_str(), p.proj.root.string().c_str(), m.c_str(), user_config_dir().string().c_str(), m.c_str());
}

int cmd_check(const Paths& paths, const Args& a) {
    auto p = prepare(paths, a, true);
    if (!p) return 1;
    auto& proj = p->proj;
    std::printf("\nSources (%zu):\n", proj.sources.size());
    for (auto& s : proj.sources) std::printf("  %s\n", fs::relative(s, proj.root).string().c_str());
    for (auto& s : proj.skipped)
        std::printf("  (skipped, duplicate modules) %s\n", fs::relative(s, proj.root).string().c_str());
    std::printf("XDC: ");
    for (auto& x : proj.xdc_files) std::printf("%s  ", fs::relative(x, proj.root).string().c_str());
    std::printf("%s\n", proj.xdc_files.empty() ? "(none)" : "");

    if (!p->standins.empty()) {
        std::printf("\nVendor primitives replaced by stand-ins:");
        for (auto& m : p->standins) std::printf(" %s", m.c_str());
        std::printf("\n");
    }
    if (!p->missing.empty()) {
        std::printf("\nUNKNOWN modules (no source, no stand-in):");
        for (auto& m : p->missing) std::printf(" %s", m.c_str());
        std::printf("\n");
    }

    // Port table
    std::map<std::string, std::vector<std::string>> by_port;
    for (auto& [b, what] : p->wiring.wiring.all_binds())
        by_port[b.port].push_back(b.str() + " -> " + what);
    const auto& top = proj.db.modules.at(proj.top);
    std::printf("\nTop-level ports of %s:\n", proj.top.c_str());
    int unwired_inputs = 0;
    for (auto& port : top.ports) {
        std::string w = port.width < 0 ? "?" : std::to_string(port.width);
        auto it = by_port.find(port.name);
        if (it == by_port.end()) {
            const char* note = port.dir == "input" ? "NOT WIRED (tied to 0)" : port.dir == "output" ? "not wired (ignored)" : "not wired";
            if (port.dir == "input") ++unwired_inputs;
            std::printf("  %-7s %-20s [%s]  %s\n", port.dir.c_str(), port.name.c_str(), w.c_str(), note);
            continue;
        }
        for (size_t i = 0; i < it->second.size(); ++i)
            std::printf("  %-7s %-20s [%s]  %s\n", i ? "" : port.dir.c_str(), i ? "" : port.name.c_str(),
                        i ? "" : w.c_str(), it->second[i].c_str());
    }
    for (auto& [port, list] : by_port) {
        bool found = false;
        for (auto& tp : top.ports) found |= tp.name == port;
        if (!found) warn("the wiring mentions port '%s', which %s does not have", port.c_str(), proj.top.c_str());
    }
    for (auto& n : p->wiring.notes) std::printf("  %s\n", n.c_str());
    std::printf("\n");
    print_warnings(*p);
    if (unwired_inputs) info("%d input port(s) are not wired and will read 0", unwired_inputs);
    return p->missing.empty() ? 0 : 1;
}

int cmd_run(const Paths& paths, const Args& a) {
    auto p = prepare(paths, a, true);
    if (!p) return 1;
    print_warnings(*p);
    if (!p->missing.empty()) {
        std::string list;
        for (auto& m : p->missing) list += " " + m;
        error("unknown modules:%s (see `vboard check`)", list.c_str());
        return 1;
    }
    BuildOptions bo;
    bo.work_dir = make_work_dir(p->proj);
    if (bo.work_dir.empty()) {
        error("cannot create a temporary build folder");
        return 1;
    }    bo.trace = !a.trace.empty();
    bo.verbose = a.verbose;
    bo.cxxrtl = a.cxxrtl;
    if (a.cxxrtl) {
        if (bo.trace) warn("--trace is not supported with --cxxrtl yet; ignoring it");
        bo.trace = false;
        warn("--cxxrtl is experimental: faster, but not yet as thoroughly checked as the default Verilator backend");
    }
    std::string err;
    auto res = build_project(p->proj, paths, bo, &err);
    if (!res && bo.cxxrtl) {
        // The experimental backend never leaves you without a simulation: fall back to Verilator.
        std::string first = split(err, '\n')[0];
        warn("--cxxrtl: %s", first.c_str());
        for (auto& line : split(err, '\n'))
            if (line != first && !trim(line).empty()) info("  %s", trim(line).c_str());
        warn("falling back to the default Verilator backend");
        bo.cxxrtl = false;
        err.clear();
        res = build_project(p->proj, paths, bo, &err);
    }
    if (!res) {
        error("%s", err.c_str());
        info("build folder kept for its logs: %s", bo.work_dir.c_str());
        return 1;
    }
    info("build done");
    if (a.verbose)
        for (auto& w : res->verilator_warnings) info("%s", w.c_str());

    fs::path wiring = res->work_dir / "wiring.toml";
    write_file(wiring, p->wiring.wiring.to_toml());

    std::vector<std::string> argv_s = {res->sim_exe.string(), "--wiring", wiring.string(), "--title",
                                       "vboard - " + p->proj.top + " on " + p->board.title};
    if (a.headless) argv_s.push_back("--headless");
    if (!a.frames.empty()) argv_s.insert(argv_s.end(), {"--frames", a.frames});
    if (!a.time_ms.empty()) argv_s.insert(argv_s.end(), {"--time-ms", a.time_ms});
    if (!a.dump.empty()) argv_s.insert(argv_s.end(), {"--dump-frames", a.dump});
    if (!a.trace.empty()) argv_s.insert(argv_s.end(), {"--trace", fs::absolute(a.trace).string()});
    if (a.fast) argv_s.push_back("--fast");
    if (a.fast_edges) argv_s.push_back("--fast-edges");
    if (a.realtime) argv_s.push_back("--realtime");
    if (a.verbose) argv_s.push_back("--verbose");
    for (auto& s : a.sets) argv_s.insert(argv_s.end(), {"--set", s});
    for (auto& s : a.ats) argv_s.insert(argv_s.end(), {"--at", s});
    for (auto& s : a.uart_send) argv_s.insert(argv_s.end(), {"--uart-send", s});
    for (auto& s : a.ps2_type) argv_s.insert(argv_s.end(), {"--ps2-type", s});
    fs::path state = project_state_file(p->proj);
    if (!a.headless && !state.empty()) argv_s.insert(argv_s.end(), {"--state", state.string()});

    // $readmemh paths resolve from the project directory (or the run directory with links to
    // memory files referenced by name only, see prepare_run_dir).
    fs::path run_dir = res->run_dir.empty() ? p->proj.root : res->run_dir;
    if (chdir(run_dir.c_str()) != 0) warn("cannot chdir to %s", run_dir.c_str());
    std::vector<char*> argv_c;
    for (auto& s : argv_s) argv_c.push_back(s.data());
    argv_c.push_back(nullptr);
    std::fflush(stdout);
    std::fflush(stderr);

    // Run the simulator as a child so the temporary build folder can be removed afterwards.
    // Ctrl-C goes to the whole process group: the simulator handles it, vboard waits and cleans up.
    pid_t pid = fork();
    if (pid == 0) {
        execv(argv_c[0], argv_c.data());
        std::fprintf(stderr, "vboard: error: cannot start %s: %s\n", argv_c[0], std::strerror(errno));
        _exit(127);
    }
    int rc = 1;
    if (pid > 0) {
        signal(SIGINT, SIG_IGN);
        signal(SIGTERM, SIG_IGN);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
        rc = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    } else {
        error("cannot start the simulator: %s", std::strerror(errno));
    }
    std::error_code ec;
    if (std::getenv("VBOARD_KEEP_BUILD")) info("build folder kept: %s", bo.work_dir.c_str());
    else fs::remove_all(bo.work_dir, ec);
    return rc;
}

}  // namespace

int main(int argc, char** argv) {
    Args a;
    if (!parse_args(argc, argv, a)) {
        usage();
        return argc < 2 ? 0 : 1;
    }
    Paths paths = Paths::locate();
    if (a.cmd == "boards") return cmd_boards(paths);
    if (a.cmd == "check") return cmd_check(paths, a);
    if (a.cmd == "run") return cmd_run(paths, a);
    if (a.cmd == "version" || a.cmd == "--version") {
        std::printf("vboard %s\n", VBOARD_VERSION);
        return 0;
    }
    if (a.cmd == "help" || a.cmd == "--help" || a.cmd == "-h") {
        usage();
        return 0;
    }
    error("unknown command '%s'", a.cmd.c_str());
    usage();
    return 1;
}

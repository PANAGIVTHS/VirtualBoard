#include "gen/build.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <regex>
#include <set>
#include <thread>

#include "vboard_config.h"

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace vb {

static fs::path self_exe() {
#if defined(__APPLE__)
    char buf[4096];
    uint32_t sz = sizeof buf;
    if (_NSGetExecutablePath(buf, &sz) == 0) return fs::weakly_canonical(buf);
    return {};
#else
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec);
#endif
}

Paths Paths::locate() {
    Paths p;
    std::error_code ec;
    p.exe_dir = self_exe().parent_path();
    fs::path share = p.exe_dir / ".." / "share" / "vboard";
    if (fs::exists(share / "boards", ec)) {
        share = fs::weakly_canonical(share, ec);
        p.boards_dir = share / "boards";
        p.primitives_dir = share / "primitives" / "xilinx";
        p.include_dir = share / "include";
        p.runtime_lib = fs::weakly_canonical(p.exe_dir / ".." / "lib" / VBOARD_RT_LIB_NAME, ec);
    } else {
        fs::path src = VBOARD_SOURCE_DIR;
        p.boards_dir = src / "boards";
        p.primitives_dir = src / "primitives" / "xilinx";
        p.include_dir = src / "src";
        p.runtime_lib = p.exe_dir / VBOARD_RT_LIB_NAME;
    }
    if (const char* d = std::getenv("VBOARD_BOARDS")) p.boards_dir = d;
    if (const char* c = std::getenv("VBOARD_CACHE")) {
        p.cache_root = c;
    } else if (const char* x = std::getenv("XDG_CACHE_HOME")) {
        p.cache_root = fs::path(x) / "vboard";
    } else if (const char* h = std::getenv("HOME")) {
        p.cache_root = fs::path(h) / ".cache" / "vboard";
    } else {
        p.cache_root = fs::temp_directory_path(ec) / "vboard";
    }
    return p;
}

fs::path user_config_dir() {
    if (const char* x = std::getenv("XDG_CONFIG_HOME")) return fs::path(x) / "vboard";
    if (const char* h = std::getenv("HOME")) return fs::path(h) / ".config" / "vboard";
    return {};
}

std::vector<fs::path> primitive_search_path(const Paths& paths, const Project& proj) {
    std::error_code ec;
    std::vector<fs::path> dirs;
    auto add = [&](const fs::path& d) {
        if (!d.empty() && fs::is_directory(d, ec)) dirs.push_back(fs::weakly_canonical(d, ec));
    };
    add(proj.root / "vboard" / "primitives");
    for (auto& d : proj.cfg.primitives) add(proj.root / d);
    if (!user_config_dir().empty()) add(user_config_dir() / "primitives");
    add(paths.primitives_dir);
    return dirs;
}

std::vector<fs::path> board_search_path(const Paths& paths, const fs::path& project_root) {
    std::error_code ec;
    std::vector<fs::path> dirs;
    auto add = [&](const fs::path& d) {
        if (!d.empty() && fs::is_directory(d, ec)) dirs.push_back(d);
    };
    if (!project_root.empty()) add(project_root / "vboard" / "boards");
    if (!user_config_dir().empty()) add(user_config_dir() / "boards");
    add(paths.boards_dir);
    return dirs;
}

fs::path find_standin(const std::vector<fs::path>& dirs, const std::string& module) {
    std::error_code ec;
    for (auto& d : dirs)
        for (const char* ext : {".sv", ".v"})
            if (fs::exists(d / (module + ext), ec)) return d / (module + ext);
    return {};
}

fs::path project_cache_dir(const Paths& paths, const Project& proj) {
    std::string name;
    for (char c : proj.root.filename().string()) name += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return paths.cache_root / (name + "-" + hex64(fnv1a(proj.root.string())).substr(0, 10));
}

int run_command(const std::string& cmd, std::string* log) {
    std::string full = cmd + " 2>&1";
    FILE* p = popen(full.c_str(), "r");
    if (!p) return -1;
    std::array<char, 4096> buf;
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), p)) > 0)
        if (log) log->append(buf.data(), n);
    int st = pclose(p);
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    return -1;
}

std::vector<ModelPort> parse_model_header(const std::string& text) {
    // e.g. VL_IN8(&clk,0,0);  VL_OUT16(&led,15,0);  VL_INW(&wide,99,0,4);  VL_IN(&x,31,0);
    static const std::regex re(R"(VL_(IN|OUT|INOUT)(8|16|64|W)?\(\s*&?(\w+)\s*,\s*(\d+)\s*,\s*(\d+))");
    std::vector<ModelPort> ports;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
        ModelPort p;
        std::string d = (*it)[1];
        p.dir = d == "IN" ? "in" : d == "OUT" ? "out" : "inout";
        p.name = (*it)[3];
        p.width = std::stoi((*it)[4]) - std::stoi((*it)[5]) + 1;
        ports.push_back(p);
    }
    return ports;
}

std::vector<std::string> negedge_signals(const std::string& src) {
    static const std::regex re(R"(trigger index \d+ is active: @\(negedge ([^)]*)\))");
    std::set<std::string> names;
    for (auto it = std::sregex_iterator(src.begin(), src.end(), re); it != std::sregex_iterator(); ++it)
        names.insert(trim(std::string((*it)[1])));
    return {names.begin(), names.end()};
}

std::string generate_glue(const std::vector<ModelPort>& ports, bool uses_dpi, const std::vector<std::string>& negedges) {
    std::string s;
    s += "// Generated by vboard " VBOARD_VERSION ". Do not edit: regenerated on every build.\n";
    s += uses_dpi ? "#define VBOARD_DPI 1\n" : "#define VBOARD_DPI 0\n";
    std::string neg;
    for (auto& n : negedges) neg += (neg.empty() ? "" : "\\n") + n;
    s += "#define VBOARD_NEGEDGE_SIGNALS \"" + neg + "\"\n";
    s += R"(#include <memory>
#include "Vmodel.h"
#include "Vmodel___024root.h"
#include "verilated.h"
#if VBOARD_DPI
#include "Vmodel__Dpi.h"
#endif
#if VM_TRACE_FST
#include "verilated_fst_c.h"
#endif
#include "runtime/glue_support.h"

namespace {

class GluedModel final : public vb::Model {
public:
    GluedModel() {
        ctx_ = std::make_unique<VerilatedContext>();
        ctx_->fatalOnError(false);
        top_ = std::make_unique<Vmodel>(ctx_.get(), "TOP");
        int prec = ctx_->timeprecision();  // e.g. -12 for ps
        ps_div_ = 1;
        ps_mul_ = 1;
        for (int p = prec; p < -12; ++p) ps_mul_ *= 10;
        for (int p = -12; p < prec; ++p) ps_div_ *= 10;
)";
    for (auto& p : ports) {
        std::string dir = p.dir == "in" ? "vb::PortDir::In" : p.dir == "out" ? "vb::PortDir::Out" : "vb::PortDir::InOut";
        s += strprintf("        ports_.push_back({\"%s\", %s, %d, (void*)&top_->%s, sizeof(top_->%s)});\n", p.name.c_str(),
                       dir.c_str(), p.width, p.name.c_str(), p.name.c_str());
    }
    s += R"(    }
    ~GluedModel() override {
        trace_close();
        top_->final();
    }
    void eval() override { top_->eval(); }
    void set_time_ps(uint64_t ps) override { ctx_->time(ps_div_ == 1 ? ps * ps_mul_ : ps / ps_div_); }
    const std::vector<vb::PortInfo>& ports() const override { return ports_; }
    bool got_finish() const override { return ctx_->gotFinish(); }
    bool trace_supported() const override { return VM_TRACE_FST != 0; }
    uint8_t* state_ptr() override { return reinterpret_cast<uint8_t*>(top_->rootp); }
    size_t state_size() const override { return sizeof(*top_->rootp); }
    bool edge_skip_allowed() const override { return true; }
    const char* negedge_signals() const override { return VBOARD_NEGEDGE_SIGNALS; }
    bool trace_open(const char* path) override {
#if VM_TRACE_FST
        trace_close();
        ctx_->traceEverOn(true);
        tfp_ = std::make_unique<VerilatedFstC>();
        top_->trace(tfp_.get(), 99);
        tfp_->open(path);
        return tfp_->isOpen();
#else
        (void)path;
        return false;
#endif
    }
    void trace_dump(uint64_t ps) override {
#if VM_TRACE_FST
        if (tfp_) tfp_->dump(ps * ps_mul_ / ps_div_);
#else
        (void)ps;
#endif
    }
    void trace_close() override {
#if VM_TRACE_FST
        if (tfp_) {
            tfp_->close();
            tfp_.reset();
        }
#endif
    }

private:
    std::unique_ptr<VerilatedContext> ctx_;
    std::unique_ptr<Vmodel> top_;
    std::vector<vb::PortInfo> ports_;
    uint64_t ps_mul_ = 1, ps_div_ = 1;
#if VM_TRACE_FST
    std::unique_ptr<VerilatedFstC> tfp_;
#endif
};

std::unique_ptr<vb::Model> make_model() { return std::make_unique<GluedModel>(); }

}  // namespace

int main(int argc, char** argv) { return vb::sim_main(argc, argv, &make_model); }
)";
    return s;
}

static uint64_t hash_file(uint64_t h, const fs::path& p) {
    h = fnv1a(p.string(), h);
    if (auto t = read_file(p)) h = fnv1a(*t, h);
    return h;
}

static uint64_t hash_dir(uint64_t h, const fs::path& d) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto& e : fs::recursive_directory_iterator(d, ec))
        if (e.is_regular_file(ec)) files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (auto& f : files) h = hash_file(h, f);
    return h;
}

std::optional<BuildResult> build_project(const Project& proj, const Paths& paths, const BuildOptions& opt,
                                         std::string* err) {
    if (opt.cxxrtl) return build_project_cxxrtl(proj, paths, opt, err);
    std::error_code ec;
    BuildResult res;
    res.work_dir = project_cache_dir(paths, proj);
    {
        std::vector<std::string> notes;
        res.run_dir = prepare_run_dir(proj, res.work_dir / "run", &notes);
        for (auto& n : notes) info("note: %s", n.c_str());
    }
    fs::path obj = res.work_dir / "obj";
    fs::path glue = res.work_dir / "vboard_glue.cpp";
    res.sim_exe = obj / "vsim";
    fs::create_directories(obj, ec);

    if (!fs::exists(paths.runtime_lib, ec)) {
        if (err) *err = "runtime library not found at " + paths.runtime_lib.string();
        return std::nullopt;
    }

    std::string verilator = std::getenv("VERILATOR") ? std::getenv("VERILATOR") : "verilator";
    std::string vver;
    if (run_command(shell_quote(verilator) + " --version", &vver) != 0) {
        if (err) *err = "cannot run '" + verilator + "' (is Verilator >= 5.0 on PATH?)";
        return std::nullopt;
    }
    vver = trim(vver);

    // Verilator command line
    std::vector<std::string> args = {verilator, "--cc", "--exe", "-O3", "--x-assign", "0", "--x-initial", "0",
                                     "-Wno-fatal", "-Wno-lint", "-Wno-style", "-Wno-TIMESCALEMOD", "-Wno-MULTITOP",
                                     "-Wno-STMTDLY", "-Wno-INITIALDLY", "--no-timing",
                                     "--top-module", proj.top, "--prefix", "Vmodel", "--Mdir", obj.string(),
                                     "-o", "vsim", "+libext+.v+.sv"};
    auto prim_dirs = primitive_search_path(paths, proj);
    for (auto& d : prim_dirs) {
        args.push_back("-y");
        args.push_back(d.string());
    }
    if (opt.threads > 1) {
        args.push_back("--threads");
        args.push_back(std::to_string(opt.threads));
    }
    if (opt.trace) args.push_back("--trace-fst");
    for (auto& d : proj.include_dirs) args.push_back("-I" + d.string());
    for (auto& d : proj.cfg.defines) args.push_back("-D" + d);
    for (auto& a : proj.cfg.verilator_args) args.push_back(a);
    for (auto& s : proj.sources) args.push_back(s.string());
    args.push_back(glue.string());
    args.push_back("-CFLAGS");
    args.push_back("-I" + paths.include_dir.string() + " -std=c++17");
    args.push_back("-LDFLAGS");
    std::string rtdir = paths.runtime_lib.parent_path().string();
    args.push_back(paths.runtime_lib.string() + " -Wl,-rpath," + rtdir + " -pthread");

    // Like Vivado, parse *.v as Verilog-2005 (where words such as `ref`, `dist` or `rand` are
    // ordinary identifiers) and *.sv as SystemVerilog. If that fails, retry with everything
    // parsed as SystemVerilog, for projects that mark .v files as SystemVerilog in Vivado.
    std::string cmd_sv;
    for (auto& a : args) cmd_sv += shell_quote(a) + " ";
    std::string cmd = shell_quote(args[0]) + " +1364-2005ext+v +1800-2017ext+sv " + cmd_sv.substr(shell_quote(args[0]).size() + 1);

    // Cache key: everything that influences the binary.
    uint64_t h = fnv1a(VBOARD_VERSION "-glue7");
    h = fnv1a(vver, h);
    h = fnv1a(cmd, h);
    for (auto& s : proj.sources) h = hash_file(h, s);
    for (auto& d : proj.include_dirs)
        for (auto& e : fs::directory_iterator(d, ec)) {
            auto ext = lower(e.path().extension().string());
            if (ext == ".vh" || ext == ".svh") h = hash_file(h, e.path());
        }
    for (auto& d : prim_dirs) h = hash_dir(h, d);
    h = hash_file(h, paths.include_dir / "runtime" / "model.h");
    h = hash_file(h, paths.include_dir / "runtime" / "glue_support.h");
    // The runtime is a shared library with a stable interface (model.h), so rebuilding it does not
    // require re-Verilating; only its path (baked into the rpath) is part of the key.
    std::string key = hex64(h);
    fs::path stamp = res.work_dir / "build.stamp";
    auto old = read_file(stamp);
    if (!opt.force && old && trim(*old) == key && fs::exists(res.sim_exe, ec)) {
        res.cached = true;
        return res;
    }
    fs::remove(stamp, ec);

    if (!fs::exists(glue, ec)) write_file(glue, "// placeholder, replaced after Verilation\n");

    info("verilating %s (%zu source files) ...", proj.top.c_str(), proj.sources.size());
    std::string vlog;
    int rc = run_command(cmd, &vlog);
    if (rc != 0) {
        std::string vlog2;
        int rc2 = run_command(cmd_sv, &vlog2);
        if (rc2 == 0) {
            info("note: the .v files only parse as SystemVerilog; treating them as such");
            rc = 0;
            vlog = std::move(vlog2);
            cmd = cmd_sv;
        }
    }
    write_file(res.work_dir / "verilator.log", cmd + "\n\n" + vlog);
    for (auto& line : split(vlog, '\n'))
        if (starts_with(line, "%Warning")) res.verilator_warnings.push_back(line);
    if (rc != 0) {
        if (err) {
            std::string errs;
            int n = 0;
            for (auto& line : split(vlog, '\n'))
                if (starts_with(line, "%Error") && n++ < 15) errs += "  " + line + "\n";
            *err = "Verilator failed (full log: " + (res.work_dir / "verilator.log").string() + ")\n" + errs;
        }
        return std::nullopt;
    }

    auto header = read_file(obj / "Vmodel.h");
    if (!header) {
        if (err) *err = "Verilator did not produce Vmodel.h";
        return std::nullopt;
    }
    auto ports = parse_model_header(*header);
    bool uses_dpi = fs::exists(obj / "Vmodel__Dpi.h", ec);
    std::string all_src;
    for (auto& e : fs::directory_iterator(obj, ec))
        if (e.path().extension() == ".cpp" && starts_with(e.path().filename().string(), "Vmodel"))
            if (auto t = read_file(e.path())) all_src += *t;
    write_file_if_changed(glue, generate_glue(ports, uses_dpi, negedge_signals(all_src)));

    int jobs = opt.jobs > 0 ? opt.jobs : static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    std::string make = "make -C " + shell_quote(obj.string()) + " -f Vmodel.mk -j" + std::to_string(jobs) +
                       " CXX=" + shell_quote(VBOARD_CXX) + " OPT_FAST=-O2 OPT_SLOW=-O1 vsim";
    info("compiling model (%d jobs) ...", jobs);
    std::string mlog;
    rc = run_command(make, &mlog);
    write_file(res.work_dir / "make.log", make + "\n\n" + mlog);
    if (rc != 0) {
        if (err) {
            std::string errs;
            int n = 0;
            for (auto& line : split(mlog, '\n'))
                if ((line.find("error") != std::string::npos || line.find("Error") != std::string::npos ||
                     line.find("undefined reference") != std::string::npos ||
                     line.find("Undefined symbols") != std::string::npos) &&
                    n++ < 15)
                    errs += "  " + line + "\n";
            *err = "C++ build failed (full log: " + (res.work_dir / "make.log").string() + ")\n" + errs;
        }
        return std::nullopt;
    }
    write_file(stamp, key + "\n");
    return res;
}

}  // namespace vb

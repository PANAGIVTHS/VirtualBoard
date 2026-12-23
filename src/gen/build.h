// Turning a project into a simulator binary: Verilator invocation and glue generation.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "common/util.h"
#include "gen/project.h"

namespace vb {

// Where vboard's own files live (works from the build tree and from an install).
struct Paths {
    fs::path exe_dir;
    fs::path boards_dir;
    fs::path primitives_dir;
    fs::path include_dir;  // contains runtime/model.h
    fs::path runtime_lib;  // libvboard_rt.so / .dylib

    static Paths locate();
};

struct BuildOptions {
    int jobs = 0;           // 0 = number of CPUs
    bool trace = false;     // compile FST tracing support
    bool verbose = false;
    bool cxxrtl = false;    // experimental Yosys CXXRTL backend instead of Verilator
    fs::path work_dir;      // where to build (see make_work_dir); required
};

struct BuildResult {
    fs::path sim_exe;
    fs::path run_dir;       // where to start the simulator ($readmem paths resolve from here)
    fs::path work_dir;      // the build folder (BuildOptions::work_dir)
    std::vector<std::string> verilator_warnings;
};

// Add-on folders, searched in this order (first match wins):
//   <project>/vboard/primitives, extra folders from vboard.toml `primitives = [...]`,
//   $XDG_CONFIG_HOME/vboard/primitives (~/.config/vboard/primitives), then vboard's built-in ones.
// A stand-in is a Verilog file named after the module it replaces (<MODULE>.sv or .v).
std::vector<fs::path> primitive_search_path(const Paths& paths, const Project& proj);
// Same idea for board presets: <project>/vboard/boards, ~/.config/vboard/boards, built-in.
std::vector<fs::path> board_search_path(const Paths& paths, const fs::path& project_root);
fs::path user_config_dir();
// The stand-in file for a module, or empty.
fs::path find_standin(const std::vector<fs::path>& dirs, const std::string& module);

// Fresh temporary build folder for one run (nothing is cached between runs; the caller deletes it).
fs::path make_work_dir(const Project& proj);
// Where the switch positions of a project are remembered between runs.
fs::path project_state_file(const Project& proj);

std::optional<BuildResult> build_project(const Project& proj, const Paths& paths, const BuildOptions& opt,
                                         std::string* err);
std::optional<BuildResult> build_project_cxxrtl(const Project& proj, const Paths& paths, const BuildOptions& opt,
                                                std::string* err);
std::string generate_cxxrtl_glue(const std::vector<std::pair<std::string, std::string>>& fast_fall);
std::vector<std::pair<std::string, std::string>> cxxrtl_fast_fall_ports(const std::string& generated_code);

// Port declarations parsed from a Verilator-generated model header.
struct ModelPort {
    std::string name;
    std::string dir;  // in / out / inout
    int width = 1;
};
std::vector<ModelPort> parse_model_header(const std::string& header_text);
std::string generate_glue(const std::vector<ModelPort>& ports, bool uses_dpi, const std::vector<std::string>& negedges);
// Signals with falling-edge logic, from the trigger list in Verilator's generated sources.
std::vector<std::string> negedge_signals(const std::string& all_sources);

// Run a command, capturing combined output into `log`; returns the exit status.
int run_command(const std::string& cmd, std::string* log);

}  // namespace vb

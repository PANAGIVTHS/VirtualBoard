// Project discovery: sources, XDC files, vboard.toml overrides and the top module.
#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "common/util.h"
#include "gen/verilog_scan.h"
#include "wiring/xdc.h"

namespace vb {

struct ProjectConfig {
    std::string top;
    std::string board;
    std::vector<std::string> sources;  // directories or files, relative to project root
    std::vector<std::string> exclude;  // directory names, paths or glob patterns
    std::vector<std::string> xdc;
    std::map<std::string, std::string> wire;
    std::string vga_mode;
    std::vector<std::string> verilator_args;
    std::vector<std::string> defines;
    std::vector<std::string> primitives;  // extra stand-in folders (relative to the project)

    static std::optional<ProjectConfig> load(const fs::path& file, std::string* err);
};

struct Project {
    fs::path root;
    bool has_config = false;
    ProjectConfig cfg;
    std::vector<fs::path> sources;  // files passed to Verilator (deduplicated by module)
    std::vector<fs::path> skipped;  // files skipped because they only redefine modules
    std::vector<fs::path> xdc_files;
    std::vector<fs::path> include_dirs;
    VerilogDB db;
    std::string top;
    std::string top_reason;
    Xdc xdc;
    std::vector<std::string> warnings;
    std::vector<std::string> notes;

    // Add a source file found outside the project directory (see resolve_missing_modules).
    bool add_source(const fs::path& file);
};

// For modules the top needs but no source defines (and that are not in `skip`, e.g. vendor
// primitives with stand-ins), look for a file defining them in neighbouring folders: Vivado
// projects often reference sources from sibling directories. Adds what it finds to `proj`.
void resolve_missing_modules(Project& proj, const std::set<std::string>& skip);

// Directory to run the simulation (and the Yosys build) in. $readmemh/$readmemb file names are
// resolved like Vivado does: relative to the project, or else by file name anywhere in the
// project (Vivado finds memory files added to the project by name). The directory mirrors the
// project's top-level entries and adds links for such files. Returns the project root itself
// when no link is needed.
fs::path prepare_run_dir(const Project& proj, const fs::path& run_dir, std::vector<std::string>* notes);

// `top_override` (from --top) beats vboard.toml which beats auto-detection.
std::optional<Project> discover_project(const fs::path& dir, const std::string& top_override, std::string* err);

// Default exclusion rules (testbenches, Vivado run/sim output, netlist stubs).
bool is_excluded_file(const fs::path& rel, const std::vector<std::string>& extra);

}  // namespace vb

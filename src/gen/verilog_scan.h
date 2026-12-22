// Lightweight Verilog/SystemVerilog scanner: module names, ports and instantiations.
// Not a parser; just enough for top detection, duplicate detection and `vboard check`.
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

#include "common/util.h"

namespace vb {

struct ScannedPort {
    std::string name;
    std::string dir;  // input / output / inout / "" (unknown)
    int width = -1;   // -1 when the range isn't numeric
};

struct ScannedModule {
    std::string name;
    fs::path file;
    std::vector<ScannedPort> ports;
    std::set<std::string> instantiates;  // module types instantiated in the body
};

struct VerilogDB {
    std::map<std::string, ScannedModule> modules;
    std::vector<std::string> duplicates;  // "module X in a.v and b.v"

    // Scan one file; returns the module names it defines.
    std::vector<std::string> scan_file(const fs::path& file);
    void scan_text(const std::string& text, const fs::path& file, std::vector<std::string>* defined = nullptr);

    // Modules never instantiated by another scanned module.
    std::vector<std::string> roots() const;
    // Instantiated module types that no scanned file defines.
    std::set<std::string> undefined() const;
    // Undefined modules reachable from `top` (what actually needs stand-ins).
    std::set<std::string> undefined_from(const std::string& top) const;
};

}  // namespace vb

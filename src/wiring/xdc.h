// Minimal XDC (Tcl subset) reader: PACKAGE_PIN assignments and create_clock periods.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "wiring/wiring.h"

namespace vb {

struct XdcClock {
    std::string name;
    std::vector<std::string> ports;  // port names (without bit index)
    double period_ns = 0;
};

struct Xdc {
    // Port bit -> package pin. When a port bit is assigned several times the last one wins,
    // matching Vivado. `order` keeps the first-seen order of port bits for stable output.
    std::map<Bind, std::string> pins;
    std::vector<Bind> order;
    std::map<Bind, std::vector<std::string>> history;  // every pin a port bit was given, in order
    std::vector<XdcClock> clocks;
    std::vector<std::string> warnings;

    // Parse and merge one XDC file's text. `source` is used in messages.
    void parse(const std::string& text, const std::string& source);

    // One line per port bit that was constrained to several pins (only the last one counts).
    std::vector<std::string> reassignment_notes() const;
};

}  // namespace vb

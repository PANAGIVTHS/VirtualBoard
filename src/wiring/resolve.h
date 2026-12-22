// Joins a board preset with the project's XDC (and optional [wire] overrides) into a Wiring.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "wiring/board.h"
#include "wiring/wiring.h"
#include "wiring/xdc.h"

namespace vb {

struct ResolveResult {
    Wiring wiring;
    std::vector<std::string> warnings;
    std::vector<std::string> notes;
};

// `overrides` maps "port" or "port[bit]" to a peripheral spec such as "button:BTNC",
// "switch:0", "led:3", "clock", "vga:red:3", "vga:hsync", "seg:a", "anode:2", "uart:tx" or "none".
ResolveResult resolve_wiring(const Board& board, const Xdc& xdc,
                             const std::map<std::string, std::string>& overrides = {});

// How many of the XDC's pins exist on this board (used to guess the board).
int board_match_score(const Board& board, const Xdc& xdc);

}  // namespace vb

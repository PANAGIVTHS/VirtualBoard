// Interactive front end: SDL2 window + Dear ImGui controls. Runs on the main thread while the
// simulation runs on its own thread.
#pragma once

#include <string>

#include "runtime/sim.h"

namespace vb {

struct UiOptions {
    std::string title = "vboard";
    int quit_after_frames = 0;    // testing: close after N UI frames
    std::string screenshot;       // testing: save the last UI frame (PNG) before closing
};

int run_ui(Sim& sim, const UiOptions& opt);

}  // namespace vb

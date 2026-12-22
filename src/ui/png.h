#pragma once

#include <string>

#include "periph/vga.h"

namespace vb {

// Save an ARGB frame as an RGB PNG.
bool write_png(const std::string& path, const Frame& f);

}  // namespace vb

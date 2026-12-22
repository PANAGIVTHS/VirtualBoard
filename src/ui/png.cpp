#include "ui/png.h"

#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace vb {

bool write_png(const std::string& path, const Frame& f) {
    if (f.w <= 0 || f.h <= 0) return false;
    std::vector<unsigned char> rgb(static_cast<size_t>(f.w) * static_cast<size_t>(f.h) * 3);
    for (size_t i = 0; i < f.px.size() && i * 3 + 2 < rgb.size(); ++i) {
        uint32_t p = f.px[i];
        rgb[i * 3 + 0] = static_cast<unsigned char>(p >> 16);
        rgb[i * 3 + 1] = static_cast<unsigned char>(p >> 8);
        rgb[i * 3 + 2] = static_cast<unsigned char>(p);
    }
    return stbi_write_png(path.c_str(), f.w, f.h, 3, rgb.data(), f.w * 3) != 0;
}

}  // namespace vb

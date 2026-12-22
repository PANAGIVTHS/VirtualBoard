// Board presets (boards/<name>.toml): what is physically attached to each FPGA pin.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "common/util.h"

namespace vb {

struct Board {
    struct Clock {
        std::string name, pin;
        double freq_hz = 0;
    };
    struct Switch {
        std::string name, pin, key;
    };
    struct Button {
        std::string name, pin, key;
        bool active_low = false;
    };
    struct Led {
        std::string name, pin;
    };
    struct Vga {
        bool present = false;
        std::vector<std::string> red, green, blue;  // LSB first
        std::string hsync, vsync;
    };
    struct SevenSeg {
        bool present = false;
        std::vector<std::string> segments;  // a..g, dp
        std::vector<std::string> anodes;    // digit 0 = rightmost
        bool seg_active_low = true, an_active_low = true;
    };
    struct Uart {
        bool present = false;
        std::string tx, rx;  // tx: FPGA -> host, rx: host -> FPGA
        int baud = 115200;
    };

    struct Ps2 {
        bool present = false;
        std::string clk, data;
    };

    std::string name, title, part;
    fs::path file;
    std::vector<Clock> clocks;
    Vga vga;
    std::vector<Switch> switches;
    std::vector<Button> buttons;
    std::vector<Led> leds;
    SevenSeg sevenseg;
    Uart uart;
    Ps2 ps2;

    static std::optional<Board> load(const fs::path& file, std::string* err);
    static std::optional<Board> parse(const std::string& text, std::string* err);

    // All pins the preset knows about.
    std::vector<std::string> all_pins() const;
};

// Directory scan: boards/<name>.toml
std::vector<fs::path> list_board_files(const fs::path& boards_dir);

}  // namespace vb

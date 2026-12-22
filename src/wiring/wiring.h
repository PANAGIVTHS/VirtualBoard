// Resolved wiring: which top-level port bits drive / are driven by which board peripheral.
// Produced by the resolver (board preset + XDC + vboard.toml) and consumed by the runtime.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vb {

// One bit of a top-level port, written "port[bit]" (or just "port" for bit 0).
struct Bind {
    std::string port;
    int bit = 0;

    std::string str() const;
    static std::optional<Bind> parse(std::string_view s);
    bool operator==(const Bind& o) const { return port == o.port && bit == o.bit; }
    bool operator<(const Bind& o) const { return port != o.port ? port < o.port : bit < o.bit; }
};
using Binds = std::vector<Bind>;

struct ClockWire {
    std::string name, pin;
    double freq_hz = 0;
    Binds binds;
};

struct SwitchWire {
    std::string name, key, pin;
    Binds binds;
};

struct ButtonWire {
    std::string name, key, pin;
    bool active_low = false;  // pressed reads as 0 (e.g. Nexys CPU_RESETN)
    Binds binds;
};

struct LedWire {
    std::string name, pin;
    Binds binds;
};

struct VgaWire {
    bool present = false;
    std::vector<Binds> red, green, blue;  // per board pin, LSB first
    Binds hsync, vsync;
    std::string mode;  // optional forced mode, e.g. "640x480@60"
};

struct SevenSegWire {
    bool present = false;
    std::vector<Binds> segments;  // a, b, c, d, e, f, g, dp
    std::vector<Binds> anodes;    // digit 0 = rightmost
    bool seg_active_low = true;
    bool an_active_low = true;
};

struct UartWire {
    bool present = false;
    Binds tx;  // FPGA output -> terminal
    Binds rx;  // terminal -> FPGA input
    int baud = 115200;
};

struct Ps2Wire {
    bool present = false;
    Binds clk, data;  // driven by the keyboard (inputs of the design)
};

// A constrained pin the board preset has no peripheral for (Pmod, RGB LED, audio, ...).
// The UI shows a toggle for design inputs and an indicator for design outputs.
struct ExtraWire {
    std::string name, pin;
    Binds binds;
};

struct Wiring {
    std::string board;
    std::vector<ClockWire> clocks;
    VgaWire vga;
    std::vector<SwitchWire> switches;
    std::vector<ButtonWire> buttons;
    std::vector<LedWire> leds;
    SevenSegWire sevenseg;
    UartWire uart;
    Ps2Wire ps2;
    std::vector<ExtraWire> extra;

    std::string to_toml() const;
    static std::optional<Wiring> from_toml(const std::string& text, std::string* err);

    // Every bind with a human-readable peripheral description ("SW0", "VGA red[3]", ...).
    std::vector<std::pair<Bind, std::string>> all_binds() const;
};

}  // namespace vb

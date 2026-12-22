// Registry of clock-manager stand-ins (MMCM / PLL) found while the model initialises.
#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace vb {

struct ClockGenOutput {
    bool set = false;  // the stand-in reported this output
    double divide = 1, phase_deg = 0, duty = 0.5;
};

struct ClockGen {
    std::string scope, kind;
    uint8_t* clk = nullptr;  // vb_clk storage
    size_t clk_bytes = 0;
    uint8_t* locked = nullptr;
    double clkin_period_ns = 0, mult = 1;
    int divclk = 1;
    std::array<ClockGenOutput, 8> out;

    double vco_mhz() const { return clkin_period_ns > 0 ? 1000.0 / clkin_period_ns * mult / divclk : 0; }
    double out_period_ps(int i) const { return clkin_period_ns * 1000.0 * divclk * out[i].divide / mult; }
};

// Global because DPI calls arrive with no context pointer. Cleared before each model is created.
class ClockGenRegistry {
public:
    static ClockGenRegistry& get();
    void clear();
    void add(ClockGen g);
    void set_output(const std::string& scope, int index, const ClockGenOutput& o);
    std::vector<ClockGen> snapshot();

private:
    std::mutex mu_;
    std::vector<ClockGen> gens_;
};

}  // namespace vb

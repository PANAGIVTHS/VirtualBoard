// Interface between the generated glue (compiled with the Verilated model) and the vboard
// runtime library. Kept free of Verilator types so the runtime doesn't depend on its headers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace vb {

enum class PortDir { In, Out, InOut };

struct PortInfo {
    const char* name;
    PortDir dir;
    int width;
    void* data;    // Verilator storage (CData/SData/IData/QData or VlWide words), little endian
    size_t bytes;  // sizeof the storage
};

class Model {
public:
    virtual ~Model() = default;
    virtual void eval() = 0;
    virtual void set_time_ps(uint64_t ps) = 0;
    virtual const std::vector<PortInfo>& ports() const = 0;
    virtual bool got_finish() const = 0;
    virtual bool trace_supported() const { return false; }
    virtual bool trace_open(const char* path) {
        (void)path;
        return false;
    }
    virtual void trace_dump(uint64_t ps) { (void)ps; }
    virtual void trace_close() {}
};

using ModelFactory = std::unique_ptr<Model> (*)();

// Entry point of every simulator binary (called from the generated main()).
int sim_main(int argc, char** argv, ModelFactory make_model);

// Called (via DPI) by clock-manager stand-ins when they initialise.
// `clk` points at the stand-in's `vb_clk` register (one bit per output), `locked` at `vb_locked`.
void clkgen_register(const char* scope, const char* kind, uint8_t* clk, size_t clk_bytes, uint8_t* locked,
                     double clkin_period_ns, double mult, int divclk);
void clkgen_output(const char* scope, int index, double divide, double phase_deg, double duty);

}  // namespace vb

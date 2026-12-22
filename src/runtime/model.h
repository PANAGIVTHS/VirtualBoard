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
    // False when the model has no notion of time ($time), so set_time_ps() can be skipped.
    virtual bool uses_time() const { return true; }
    // Exact falling-edge shortcut (CXXRTL backend): when the model has proven that a falling
    // edge on this input port changes nothing, skip_falling() updates its edge-detection state
    // instead of a full eval().
    virtual bool can_skip_falling(int port) const {
        (void)port;
        return false;
    }
    virtual void skip_falling(int port) { (void)port; }
    virtual const std::vector<PortInfo>& ports() const = 0;
    virtual bool got_finish() const = 0;
    virtual bool trace_supported() const { return false; }
    // Raw model state (the Verilated root object), used to verify and replay no-op clock edges.
    virtual uint8_t* state_ptr() { return nullptr; }
    virtual size_t state_size() const { return 0; }
    virtual bool edge_skip_allowed() const { return false; }
    // Newline-separated signals that have negedge logic (top-level port names or hierarchical
    // paths); clocks driving them always get a real eval() on falling edges.
    virtual const char* negedge_signals() const { return ""; }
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

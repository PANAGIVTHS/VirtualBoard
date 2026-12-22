// Included only by the generated glue file, which is compiled together with the Verilated model.
// Implements the DPI functions used by the primitive stand-ins in primitives/xilinx.
#pragma once

#include "runtime/model.h"
#include "verilated.h"

// Only designs that use DPI (i.e. a clock-manager stand-in) link Verilator's DPI support.
// The generator defines VBOARD_DPI from whether Verilator produced a DPI header, which works on
// every Verilator version (VM_DPI is not defined by all of them).
#if VBOARD_DPI
#include "svdpi.h"
#include "verilated_syms.h"

namespace vb_glue {

inline const VerilatedScope* current_scope(const char** name) {
    *name = svGetNameFromScope(svGetScope());
    return *name ? Verilated::threadContextp()->scopeFind(*name) : nullptr;
}

inline uint8_t* var_ptr(const VerilatedScope* s, const char* var, size_t* bytes) {
    if (!s) return nullptr;
    VerilatedVar* v = s->varFind(var);
    if (!v) return nullptr;
    if (bytes) *bytes = v->entSize();
    return static_cast<uint8_t*>(v->datap());
}

}  // namespace vb_glue

extern "C" void vboard_clkgen_register(const char* kind, double clkin_period_ns, double mult, int divclk) {
    const char* name = nullptr;
    const VerilatedScope* s = vb_glue::current_scope(&name);
    size_t bytes = 0;
    uint8_t* clk = vb_glue::var_ptr(s, "vb_clk", &bytes);
    uint8_t* locked = vb_glue::var_ptr(s, "vb_locked", nullptr);
    vb::clkgen_register(name ? name : "?", kind, clk, bytes, locked, clkin_period_ns, mult, divclk);
}

extern "C" void vboard_clkgen_output(int index, double divide, double phase_deg, double duty) {
    const char* name = svGetNameFromScope(svGetScope());
    vb::clkgen_output(name ? name : "?", index, divide, phase_deg, duty);
}

#endif  // VBOARD_DPI

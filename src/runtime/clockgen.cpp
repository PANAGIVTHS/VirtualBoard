#include "runtime/clockgen.h"

#include "runtime/model.h"

namespace vb {

ClockGenRegistry& ClockGenRegistry::get() {
    static ClockGenRegistry r;
    return r;
}

void ClockGenRegistry::clear() {
    std::lock_guard<std::mutex> l(mu_);
    gens_.clear();
}

void ClockGenRegistry::add(ClockGen g) {
    std::lock_guard<std::mutex> l(mu_);
    for (auto& x : gens_)
        if (x.scope == g.scope) {
            x = std::move(g);
            return;
        }
    gens_.push_back(std::move(g));
}

void ClockGenRegistry::set_output(const std::string& scope, int index, const ClockGenOutput& o) {
    std::lock_guard<std::mutex> l(mu_);
    if (index < 0 || index >= 8) return;
    for (auto& x : gens_)
        if (x.scope == scope) x.out[static_cast<size_t>(index)] = o;
}

std::vector<ClockGen> ClockGenRegistry::snapshot() {
    std::lock_guard<std::mutex> l(mu_);
    return gens_;
}

void clkgen_register(const char* scope, const char* kind, uint8_t* clk, size_t clk_bytes, uint8_t* locked,
                     double clkin_period_ns, double mult, int divclk) {
    ClockGen g;
    g.scope = scope ? scope : "";
    g.kind = kind ? kind : "";
    g.clk = clk;
    g.clk_bytes = clk_bytes;
    g.locked = locked;
    g.clkin_period_ns = clkin_period_ns;
    g.mult = mult > 0 ? mult : 1;
    g.divclk = divclk > 0 ? divclk : 1;
    ClockGenRegistry::get().add(std::move(g));
}

void clkgen_output(const char* scope, int index, double divide, double phase_deg, double duty) {
    ClockGenOutput o;
    o.set = true;
    o.divide = divide > 0 ? divide : 1;
    o.phase_deg = phase_deg;
    o.duty = duty > 0 && duty < 1 ? duty : 0.5;
    ClockGenRegistry::get().set_output(scope ? scope : "", index, o);
}

}  // namespace vb

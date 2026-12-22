#include "runtime/pins.h"

namespace vb {

PinRef resolve_pin(const Model& m, const Bind& b, std::string* why) {
    const auto& ports = m.ports();
    for (size_t i = 0; i < ports.size(); ++i) {
        if (b.port != ports[i].name) continue;
        if (b.bit < 0 || b.bit >= ports[i].width) {
            if (why) *why = b.str() + ": bit out of range (port is " + std::to_string(ports[i].width) + " bits)";
            return {};
        }
        PinRef r;
        r.p = static_cast<uint8_t*>(ports[i].data) + b.bit / 8;
        r.mask = static_cast<uint8_t>(1u << (b.bit % 8));
        r.port = static_cast<int>(i);
        return r;
    }
    if (why) *why = "top module has no port '" + b.port + "'";
    return {};
}

void OutputWatch::add_port(const Model& m, int idx) {
    for (auto& w : ports_)
        if (w.index == idx) return;
    const auto& p = m.ports()[static_cast<size_t>(idx)];
    W w{static_cast<const uint8_t*>(p.data), p.bytes, snap_.size(), idx};
    snap_.resize(snap_.size() + p.bytes);
    std::memcpy(snap_.data() + w.off, w.p, w.n);
    ports_.push_back(w);
}

}  // namespace vb

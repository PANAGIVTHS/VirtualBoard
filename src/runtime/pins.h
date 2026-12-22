// Bit-level access to model ports and change detection for output ports.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "runtime/model.h"
#include "wiring/wiring.h"

namespace vb {

// One bit inside a port's storage (Verilator stores ports little endian).
struct PinRef {
    uint8_t* p = nullptr;
    uint8_t mask = 0;
    int port = -1;  // index into Model::ports()

    explicit operator bool() const { return p != nullptr; }
    bool get() const { return p && (*p & mask); }
    void set(bool v) const {
        if (!p) return;
        if (v) *p |= mask;
        else *p &= static_cast<uint8_t>(~mask);
    }
};

// Resolve a bind against the model's ports. Returns an empty PinRef (and a message) on failure.
PinRef resolve_pin(const Model& m, const Bind& b, std::string* why);

// Snapshot of a set of output ports; changed() is true when any of them changed since last call.
class OutputWatch {
public:
    void add_port(const Model& m, int port_index);
    bool empty() const { return ports_.empty(); }
    bool changed() {
        bool ch = false;
        uint8_t* snap = snap_.data();
        for (auto& w : ports_) {
            if (w.n == 1) {  // Verilator: scalar or <= 8-bit ports
                if (*w.p != snap[w.off]) {
                    snap[w.off] = *w.p;
                    ch = true;
                }
            } else if (w.n == 4) {  // CXXRTL chunks / Verilator 32-bit ports
                uint32_t a, b;
                std::memcpy(&a, w.p, 4);
                std::memcpy(&b, snap + w.off, 4);
                if (a != b) {
                    std::memcpy(snap + w.off, &a, 4);
                    ch = true;
                }
            } else if (std::memcmp(w.p, snap + w.off, w.n) != 0) {
                std::memcpy(snap + w.off, w.p, w.n);
                ch = true;
            }
        }
        return ch;
    }

private:
    struct W {
        const uint8_t* p;
        size_t n, off;
        int index;
    };
    std::vector<W> ports_;
    std::vector<uint8_t> snap_;
};

}  // namespace vb

#include "wiring/resolve.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <set>

#include "common/util.h"

namespace vb {

namespace {

std::string upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

Wiring skeleton(const Board& b) {
    Wiring w;
    w.board = b.name;
    for (auto& c : b.clocks) w.clocks.push_back({c.name, c.pin, c.freq_hz, {}});
    if (b.vga.present) {
        w.vga.present = true;
        w.vga.red.resize(b.vga.red.size());
        w.vga.green.resize(b.vga.green.size());
        w.vga.blue.resize(b.vga.blue.size());
    }
    for (auto& s : b.switches) w.switches.push_back({s.name, s.key, s.pin, {}});
    for (auto& s : b.buttons) w.buttons.push_back({s.name, s.key, s.pin, s.active_low, {}});
    for (auto& s : b.leds) w.leds.push_back({s.name, s.pin, {}});
    if (b.sevenseg.present) {
        w.sevenseg.present = true;
        w.sevenseg.segments.resize(b.sevenseg.segments.size());
        w.sevenseg.anodes.resize(b.sevenseg.anodes.size());
        w.sevenseg.seg_active_low = b.sevenseg.seg_active_low;
        w.sevenseg.an_active_low = b.sevenseg.an_active_low;
    }
    if (b.uart.present) {
        w.uart.present = true;
        w.uart.baud = b.uart.baud;
    }
    w.ps2.present = b.ps2.present;
    return w;
}

// pin (upper case) -> slot in the wiring
std::map<std::string, std::function<Binds*(Wiring&)>> pin_slots(const Board& b) {
    std::map<std::string, std::function<Binds*(Wiring&)>> m;
    auto add = [&](const std::string& pin, std::function<Binds*(Wiring&)> f) {
        if (!pin.empty()) m[upper(pin)] = std::move(f);
    };
    for (size_t i = 0; i < b.clocks.size(); ++i) add(b.clocks[i].pin, [i](Wiring& w) { return &w.clocks[i].binds; });
    for (size_t i = 0; i < b.vga.red.size(); ++i) add(b.vga.red[i], [i](Wiring& w) { return &w.vga.red[i]; });
    for (size_t i = 0; i < b.vga.green.size(); ++i) add(b.vga.green[i], [i](Wiring& w) { return &w.vga.green[i]; });
    for (size_t i = 0; i < b.vga.blue.size(); ++i) add(b.vga.blue[i], [i](Wiring& w) { return &w.vga.blue[i]; });
    if (b.vga.present) {
        add(b.vga.hsync, [](Wiring& w) { return &w.vga.hsync; });
        add(b.vga.vsync, [](Wiring& w) { return &w.vga.vsync; });
    }
    for (size_t i = 0; i < b.switches.size(); ++i) add(b.switches[i].pin, [i](Wiring& w) { return &w.switches[i].binds; });
    for (size_t i = 0; i < b.buttons.size(); ++i) add(b.buttons[i].pin, [i](Wiring& w) { return &w.buttons[i].binds; });
    for (size_t i = 0; i < b.leds.size(); ++i) add(b.leds[i].pin, [i](Wiring& w) { return &w.leds[i].binds; });
    for (size_t i = 0; i < b.sevenseg.segments.size(); ++i)
        add(b.sevenseg.segments[i], [i](Wiring& w) { return &w.sevenseg.segments[i]; });
    for (size_t i = 0; i < b.sevenseg.anodes.size(); ++i)
        add(b.sevenseg.anodes[i], [i](Wiring& w) { return &w.sevenseg.anodes[i]; });
    if (b.uart.present) {
        add(b.uart.tx, [](Wiring& w) { return &w.uart.tx; });
        add(b.uart.rx, [](Wiring& w) { return &w.uart.rx; });
    }
    if (b.ps2.present) {
        add(b.ps2.clk, [](Wiring& w) { return &w.ps2.clk; });
        add(b.ps2.data, [](Wiring& w) { return &w.ps2.data; });
    }
    return m;
}

// Every bind list in the wiring, for removing a port bit everywhere.
std::vector<Binds*> all_lists(Wiring& w) {
    std::vector<Binds*> v;
    for (auto& c : w.clocks) v.push_back(&c.binds);
    for (auto* ch : {&w.vga.red, &w.vga.green, &w.vga.blue})
        for (auto& b : *ch) v.push_back(&b);
    v.push_back(&w.vga.hsync);
    v.push_back(&w.vga.vsync);
    for (auto& s : w.switches) v.push_back(&s.binds);
    for (auto& s : w.buttons) v.push_back(&s.binds);
    for (auto& s : w.leds) v.push_back(&s.binds);
    for (auto& s : w.sevenseg.segments) v.push_back(&s);
    for (auto& s : w.sevenseg.anodes) v.push_back(&s);
    v.push_back(&w.uart.tx);
    v.push_back(&w.uart.rx);
    v.push_back(&w.ps2.clk);
    v.push_back(&w.ps2.data);
    for (auto& e : w.extra) v.push_back(&e.binds);
    return v;
}

// Index by number ("3") or by name (case-insensitive).
template <class V, class NameOf>
int find_index(const V& v, const std::string& sel, NameOf name_of) {
    if (sel.empty()) return v.empty() ? -1 : 0;
    char* end = nullptr;
    long n = std::strtol(sel.c_str(), &end, 10);
    if (end && *end == 0) return n >= 0 && n < static_cast<long>(v.size()) ? static_cast<int>(n) : -1;
    for (size_t i = 0; i < v.size(); ++i)
        if (iequals(name_of(v[i]), sel)) return static_cast<int>(i);
    return -1;
}

// Resolve an override target like "button:BTNC" to a bind list (nullptr for "none").
Binds* override_slot(Wiring& w, const std::string& spec, bool& ok) {
    ok = true;
    auto parts = split(spec, ':');
    for (auto& p : parts) p = trim(p);
    std::string kind = lower(parts[0]);
    std::string a = parts.size() > 1 ? parts[1] : "", c = parts.size() > 2 ? parts[2] : "";
    auto by_name = [](const auto& x) { return x.name; };
    int i;
    if (kind == "none") return nullptr;
    if (kind == "clock" && (i = find_index(w.clocks, a, by_name)) >= 0) return &w.clocks[i].binds;
    if (kind == "switch" || kind == "sw") {
        if ((i = find_index(w.switches, a, by_name)) >= 0) return &w.switches[i].binds;
    } else if (kind == "button" || kind == "btn") {
        if ((i = find_index(w.buttons, a, by_name)) >= 0) return &w.buttons[i].binds;
    } else if (kind == "led") {
        if ((i = find_index(w.leds, a, by_name)) >= 0) return &w.leds[i].binds;
    } else if (kind == "vga" && w.vga.present) {
        std::string ch = lower(a);
        if (ch == "hsync") return &w.vga.hsync;
        if (ch == "vsync") return &w.vga.vsync;
        std::vector<Binds>* v = ch == "red" ? &w.vga.red : ch == "green" ? &w.vga.green : ch == "blue" ? &w.vga.blue : nullptr;
        if (v && !v->empty()) {
            int bit = c.empty() ? static_cast<int>(v->size()) - 1 : std::atoi(c.c_str());
            if (bit >= 0 && bit < static_cast<int>(v->size())) return &(*v)[bit];
        }
    } else if ((kind == "seg" || kind == "segment") && w.sevenseg.present) {
        static const std::string names = "abcdefgp";
        int idx = a.size() == 1 && names.find(static_cast<char>(std::tolower(a[0]))) != std::string::npos
                      ? static_cast<int>(names.find(static_cast<char>(std::tolower(a[0]))))
                      : std::atoi(a.c_str());
        if (lower(a) == "dp") idx = 7;
        if (idx >= 0 && idx < static_cast<int>(w.sevenseg.segments.size())) return &w.sevenseg.segments[idx];
    } else if ((kind == "anode" || kind == "an") && w.sevenseg.present) {
        int idx = std::atoi(a.c_str());
        if (idx >= 0 && idx < static_cast<int>(w.sevenseg.anodes.size())) return &w.sevenseg.anodes[idx];
    } else if (kind == "ps2" && w.ps2.present) {
        if (lower(a) == "clk") return &w.ps2.clk;
        if (lower(a) == "data") return &w.ps2.data;
    } else if (kind == "uart" && w.uart.present) {
        if (lower(a) == "tx") return &w.uart.tx;
        if (lower(a) == "rx") return &w.uart.rx;
    }
    ok = false;
    return nullptr;
}

}  // namespace

int board_match_score(const Board& board, const Xdc& xdc) {
    std::set<std::string> pins;
    for (auto& p : board.all_pins()) pins.insert(upper(p));
    int score = 0;
    for (auto& [bind, pin] : xdc.pins)
        if (pins.count(upper(pin))) ++score;
    return score;
}

ResolveResult resolve_wiring(const Board& board, const Xdc& xdc, const std::map<std::string, std::string>& overrides) {
    ResolveResult r;
    r.wiring = skeleton(board);
    auto slots = pin_slots(board);

    for (auto& bind : xdc.order) {
        const std::string& pin = xdc.pins.at(bind);
        auto it = slots.find(upper(pin));
        if (it == slots.end()) {
            r.wiring.extra.push_back({bind.str(), pin, {bind}});
            r.notes.push_back(bind.str() + " is on pin " + pin + ", which has no " + board.name +
                              " peripheral; shown under \"Other pins\"");
            continue;
        }
        it->second(r.wiring)->push_back(bind);
    }

    for (auto& [key, spec] : overrides) {
        auto bind = Bind::parse(key);
        if (!bind) {
            r.warnings.push_back("[wire] cannot parse port '" + key + "'");
            continue;
        }
        bool ok;
        Binds* slot = override_slot(r.wiring, spec, ok);
        if (!ok) {
            r.warnings.push_back("[wire] unknown target '" + spec + "' for " + key);
            continue;
        }
        for (Binds* l : all_lists(r.wiring)) l->erase(std::remove(l->begin(), l->end(), *bind), l->end());
        if (slot) slot->push_back(*bind);
        r.notes.push_back("[wire] " + bind->str() + " -> " + spec);
    }

    // Cross-check create_clock periods against the preset's clock frequency.
    for (auto& c : r.wiring.clocks)
        for (auto& b : c.binds)
            for (auto& xc : xdc.clocks)
                if (std::find(xc.ports.begin(), xc.ports.end(), b.port) != xc.ports.end() && c.freq_hz > 0) {
                    double preset_ns = 1e9 / c.freq_hz;
                    if (std::fabs(preset_ns - xc.period_ns) > 0.01 * preset_ns)
                        r.warnings.push_back(strprintf(
                            "create_clock on '%s' says %.4g ns but the %s clock on pin %s is %.4g MHz (%.4g ns); "
                            "simulating the board frequency",
                            b.port.c_str(), xc.period_ns, board.name.c_str(), c.pin.c_str(), c.freq_hz / 1e6,
                            preset_ns));
                }
    return r;
}

}  // namespace vb

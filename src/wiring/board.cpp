#include "wiring/board.h"

#include <algorithm>

#include "common/third_party_toml.h"

namespace vb {

static std::vector<std::string> str_list(const toml::node* n) {
    std::vector<std::string> out;
    if (!n) return out;
    if (auto a = n->as_array()) {
        for (auto& e : *a)
            if (auto s = e.value<std::string>()) out.push_back(*s);
    } else if (auto s = n->value<std::string>()) {
        out.push_back(*s);
    }
    return out;
}

std::optional<Board> Board::parse(const std::string& text, std::string* err) {
    toml::table t;
    try {
        t = toml::parse(text);
    } catch (const toml::parse_error& e) {
        if (err)
            *err = std::string(e.description()) + " (line " + std::to_string(e.source().begin.line) + ")";
        return std::nullopt;
    }
    Board b;
    b.name = t["name"].value_or(std::string());
    b.title = t["title"].value_or(b.name);
    b.part = t["part"].value_or(std::string());
    if (auto a = t["clock"].as_array())
        for (size_t i = 0; i < a->size(); ++i) {
            auto& c = *(*a)[i].as_table();
            Clock k;
            k.pin = c["pin"].value_or(std::string());
            k.name = c["name"].value_or("CLK" + std::to_string(i));
            k.freq_hz = c["freq_mhz"].value_or(0.0) * 1e6;
            b.clocks.push_back(k);
        }
    if (auto v = t["vga"].as_table()) {
        b.vga.present = true;
        b.vga.red = str_list(v->get("red"));
        b.vga.green = str_list(v->get("green"));
        b.vga.blue = str_list(v->get("blue"));
        b.vga.hsync = (*v)["hsync"].value_or(std::string());
        b.vga.vsync = (*v)["vsync"].value_or(std::string());
    }
    if (auto a = t["switch"].as_array())
        for (size_t i = 0; i < a->size(); ++i) {
            auto& s = *(*a)[i].as_table();
            b.switches.push_back({s["name"].value_or("SW" + std::to_string(i)), s["pin"].value_or(std::string()),
                                  s["key"].value_or(std::string())});
        }
    if (auto a = t["button"].as_array())
        for (size_t i = 0; i < a->size(); ++i) {
            auto& s = *(*a)[i].as_table();
            b.buttons.push_back({s["name"].value_or("BTN" + std::to_string(i)), s["pin"].value_or(std::string()),
                                 s["key"].value_or(std::string()), s["active_low"].value_or(false)});
        }
    if (auto a = t["led"].as_array())
        for (size_t i = 0; i < a->size(); ++i) {
            auto& s = *(*a)[i].as_table();
            b.leds.push_back({s["name"].value_or("LD" + std::to_string(i)), s["pin"].value_or(std::string())});
        }
    if (auto s = t["seven_seg"].as_table()) {
        b.sevenseg.present = true;
        b.sevenseg.segments = str_list(s->get("segments"));
        b.sevenseg.anodes = str_list(s->get("anodes"));
        bool al = (*s)["active_low"].value_or(true);
        b.sevenseg.seg_active_low = (*s)["seg_active_low"].value_or(al);
        b.sevenseg.an_active_low = (*s)["an_active_low"].value_or(al);
    }
    if (auto u = t["uart"].as_table()) {
        b.uart.present = true;
        b.uart.tx = (*u)["tx"].value_or(std::string());
        b.uart.rx = (*u)["rx"].value_or(std::string());
        b.uart.baud = static_cast<int>((*u)["baud"].value_or(int64_t{115200}));
    }
    if (auto u = t["ps2"].as_table()) {
        b.ps2.present = true;
        b.ps2.clk = (*u)["clk"].value_or(std::string());
        b.ps2.data = (*u)["data"].value_or(std::string());
    }
    if (b.name.empty()) {
        if (err) *err = "missing 'name'";
        return std::nullopt;
    }
    return b;
}

std::optional<Board> Board::load(const fs::path& file, std::string* err) {
    auto text = read_file(file);
    if (!text) {
        if (err) *err = "cannot read " + file.string();
        return std::nullopt;
    }
    std::string e;
    auto b = parse(*text, &e);
    if (!b) {
        if (err) *err = file.string() + ": " + e;
        return std::nullopt;
    }
    b->file = file;
    return b;
}

std::vector<std::string> Board::all_pins() const {
    std::vector<std::string> p;
    for (auto& c : clocks) p.push_back(c.pin);
    for (auto* v : {&vga.red, &vga.green, &vga.blue}) p.insert(p.end(), v->begin(), v->end());
    if (vga.present) {
        p.push_back(vga.hsync);
        p.push_back(vga.vsync);
    }
    for (auto& s : switches) p.push_back(s.pin);
    for (auto& s : buttons) p.push_back(s.pin);
    for (auto& s : leds) p.push_back(s.pin);
    p.insert(p.end(), sevenseg.segments.begin(), sevenseg.segments.end());
    p.insert(p.end(), sevenseg.anodes.begin(), sevenseg.anodes.end());
    if (uart.present) {
        p.push_back(uart.tx);
        p.push_back(uart.rx);
    }
    if (ps2.present) {
        p.push_back(ps2.clk);
        p.push_back(ps2.data);
    }
    p.erase(std::remove(p.begin(), p.end(), std::string()), p.end());
    return p;
}

std::vector<fs::path> list_board_files(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(dir, ec))
        if (e.path().extension() == ".toml") out.push_back(e.path());
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace vb

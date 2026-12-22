#include "wiring/xdc.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "common/util.h"

namespace vb {

namespace {

// A Tcl word: kind tells whether it was {braced}, [bracketed] or bare/"quoted".
struct Word {
    enum Kind { Bare, Brace, Bracket } kind = Bare;
    std::string text;  // contents without the outer delimiters
};

struct Command {
    std::vector<Word> words;
    int line = 0;
};

// Split Tcl source into commands. Handles braces, brackets, quotes, comments, ';' and
// backslash-newline continuations. Good enough for constraint files.
std::vector<Command> tcl_split(const std::string& src) {
    std::vector<Command> cmds;
    Command cur;
    size_t i = 0;
    int line = 1;
    auto finish = [&]() {
        if (!cur.words.empty()) cmds.push_back(std::move(cur));
        cur = Command{};
    };
    while (i < src.size()) {
        char c = src[i];
        if (c == '\\' && i + 1 < src.size() && (src[i + 1] == '\n' || src[i + 1] == '\r')) {
            i += 2;
            if (i < src.size() && src[i - 1] == '\r' && src[i] == '\n') ++i;
            ++line;
            continue;
        }
        if (c == '\n' || c == ';') {
            if (c == '\n') ++line;
            ++i;
            finish();
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        if (c == '#' && cur.words.empty()) {
            while (i < src.size() && src[i] != '\n') ++i;
            continue;
        }
        if (cur.words.empty()) cur.line = line;
        Word w;
        if (c == '{' || c == '[') {
            char open = c, close = c == '{' ? '}' : ']';
            w.kind = c == '{' ? Word::Brace : Word::Bracket;
            int depth = 1;
            size_t b = ++i;
            while (i < src.size() && depth > 0) {
                if (src[i] == '\\' && i + 1 < src.size()) {
                    i += 2;
                    continue;
                }
                if (src[i] == '\n') ++line;
                if (src[i] == open) ++depth;
                else if (src[i] == close) --depth;
                ++i;
            }
            w.text = src.substr(b, (i - 1) - b);
        } else if (c == '"') {
            size_t b = ++i;
            while (i < src.size() && src[i] != '"') {
                if (src[i] == '\\') ++i;
                ++i;
            }
            w.text = src.substr(b, i - b);
            if (i < src.size()) ++i;
        } else {
            size_t b = i;
            int depth = 0;  // allow bare words like name[3]
            while (i < src.size()) {
                char d = src[i];
                if (d == '[') ++depth;
                else if (d == ']') {
                    if (depth == 0) break;
                    --depth;
                } else if (depth == 0 && (std::isspace(static_cast<unsigned char>(d)) || d == ';')) {
                    break;
                }
                ++i;
            }
            w.text = src.substr(b, i - b);
        }
        cur.words.push_back(std::move(w));
    }
    finish();
    return cmds;
}

// Names from a `get_ports` call body, e.g. "get_ports { led[3] }" or "get_ports -quiet {a b}".
// Returns false if the bracket isn't a get_ports call.
bool get_ports_names(const std::string& bracket_body, std::vector<std::string>& names) {
    auto cmds = tcl_split(bracket_body);
    if (cmds.empty() || cmds[0].words.empty()) return false;
    auto& ws = cmds[0].words;
    if (ws[0].text != "get_ports") return false;
    for (size_t k = 1; k < ws.size(); ++k) {
        if (ws[k].kind == Word::Bare && starts_with(ws[k].text, "-")) continue;
        for (auto& n : split_ws(ws[k].text)) {
            std::string s = n;
            // nested braces like {{led[0]} {led[1]}}
            s.erase(std::remove(s.begin(), s.end(), '{'), s.end());
            s.erase(std::remove(s.begin(), s.end(), '}'), s.end());
            if (!s.empty()) names.push_back(s);
        }
    }
    return true;
}

}  // namespace

void Xdc::parse(const std::string& text, const std::string& source) {
    for (auto& cmd : tcl_split(text)) {
        auto& w = cmd.words;
        const std::string where = source + ":" + std::to_string(cmd.line);
        if (w[0].text == "set_property") {
            // set_property -dict {K V ...} [get_ports ...]   or   set_property K V [get_ports ...]
            std::string pin;
            bool has_pin = false;
            size_t objs = 0;
            if (w.size() >= 4 && w[1].text == "-dict") {
                auto kv = split_ws(w[2].text);
                for (size_t k = 0; k + 1 < kv.size(); k += 2)
                    if (iequals(kv[k], "PACKAGE_PIN")) {
                        pin = kv[k + 1];
                        has_pin = true;
                    }
                objs = 3;
            } else if (w.size() >= 4 && iequals(w[1].text, "PACKAGE_PIN")) {
                pin = w[2].text;
                has_pin = true;
                objs = 3;
            }
            if (!has_pin) continue;
            std::vector<std::string> names;
            if (objs >= w.size() || w[objs].kind != Word::Bracket || !get_ports_names(w[objs].text, names)) {
                warnings.push_back(where + ": PACKAGE_PIN without a get_ports target, ignored");
                continue;
            }
            if (names.size() != 1) {
                warnings.push_back(where + ": PACKAGE_PIN on " + std::to_string(names.size()) +
                                   " ports, ignored");
                continue;
            }
            auto b = Bind::parse(names[0]);
            if (!b) {
                warnings.push_back(where + ": cannot parse port name '" + names[0] + "'");
                continue;
            }
            if (!pins.count(*b)) order.push_back(*b);
            pins[*b] = pin;
            history[*b].push_back(pin);
        } else if (w[0].text == "create_clock") {
            XdcClock clk;
            for (size_t k = 1; k < w.size(); ++k) {
                const std::string& a = w[k].text;
                if (w[k].kind == Word::Bare && a == "-period" && k + 1 < w.size()) {
                    clk.period_ns = std::strtod(w[++k].text.c_str(), nullptr);
                } else if (w[k].kind == Word::Bare && (a == "-name" || a == "-waveform") && k + 1 < w.size()) {
                    if (a == "-name") clk.name = w[k + 1].text;
                    ++k;
                } else if (w[k].kind == Word::Bracket) {
                    std::vector<std::string> names;
                    if (get_ports_names(a, names))
                        for (auto& n : names)
                            if (auto b = Bind::parse(n)) clk.ports.push_back(b->port);
                }
            }
            if (clk.period_ns > 0 && !clk.ports.empty()) clocks.push_back(clk);
        }
    }
}

std::vector<std::string> Xdc::reassignment_notes() const {
    std::vector<std::string> out;
    for (auto& b : order) {
        auto it = history.find(b);
        if (it == history.end() || it->second.size() < 2) continue;
        std::string list;
        for (auto& p : it->second) list += (list.empty() ? "" : ", ") + p;
        out.push_back(b.str() + " is constrained to " + std::to_string(it->second.size()) + " pins (" + list +
                      "); the last one, " + it->second.back() + ", wins as in Vivado");
    }
    return out;
}

}  // namespace vb

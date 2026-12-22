#include "gen/verilog_scan.h"

#include <cctype>
#include <climits>
#include <cstdlib>
#include <functional>

namespace vb {

namespace {

struct Tok {
    enum Kind { Ident, Num, Punct, Str } kind;
    std::string text;
};

bool is_id_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '\\'; }
bool is_id_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$'; }

std::vector<Tok> tokenize(const std::string& s) {
    std::vector<Tok> out;
    size_t i = 0, n = s.size();
    while (i < n) {
        char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
        } else if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n && s[i] != '\n') ++i;
        } else if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) ++i;
            i += 2;
        } else if (c == '(' && i + 1 < n && s[i + 1] == '*' && (i + 2 >= n || s[i + 2] != ')')) {
            // (* attribute *)
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == ')')) ++i;
            i += 2;
        } else if (c == '"') {
            size_t b = ++i;
            while (i < n && s[i] != '"') {
                if (s[i] == '\\') ++i;
                ++i;
            }
            out.push_back({Tok::Str, s.substr(b, i - b)});
            ++i;
        } else if (c == '`') {
            // compiler directive: skip the directive word (and the rest of the line for most)
            size_t b = ++i;
            while (i < n && is_id_char(s[i])) ++i;
            std::string d = s.substr(b, i - b);
            if (d == "define" || d == "include" || d == "timescale" || d == "default_nettype" || d == "ifdef" ||
                d == "ifndef" || d == "elsif" || d == "undef") {
                while (i < n && s[i] != '\n') {
                    if (s[i] == '\\' && i + 1 < n) ++i;
                    ++i;
                }
            }
        } else if (is_id_start(c)) {
            size_t b = i;
            if (c == '\\') {
                while (i < n && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            } else {
                while (i < n && is_id_char(s[i])) ++i;
            }
            out.push_back({Tok::Ident, s.substr(b, i - b)});
        } else if (std::isdigit(static_cast<unsigned char>(c)) || c == '\'') {
            size_t b = i;
            while (i < n && (is_id_char(s[i]) || s[i] == '\'' || s[i] == '.')) ++i;
            out.push_back({Tok::Num, s.substr(b, i - b)});
        } else if (c == '$') {
            size_t b = i++;
            while (i < n && is_id_char(s[i])) ++i;
            out.push_back({Tok::Ident, s.substr(b, i - b)});
        } else {
            out.push_back({Tok::Punct, std::string(1, c)});
            ++i;
        }
    }
    return out;
}

const std::set<std::string>& keywords() {
    static const std::set<std::string> k = {
        "always", "always_comb", "always_ff", "always_latch", "and", "assign", "assert", "automatic", "begin",
        "bit", "buf", "byte", "case", "casex", "casez", "default", "defparam", "disable", "do", "else", "end",
        "endcase", "endfunction", "endgenerate", "endmodule", "endtask", "enum", "for", "forever", "foreach",
        "function", "generate", "genvar", "if", "initial", "inout", "input", "int", "integer", "localparam",
        "logic", "longint", "nand", "negedge", "nor", "not", "or", "output", "parameter", "posedge", "real",
        "reg", "repeat", "return", "shortint", "signed", "struct", "supply0", "supply1", "task", "time", "tri",
        "typedef", "union", "unique", "unsigned", "var", "while", "wire", "wor", "wand", "xnor", "xor", "import",
        "export", "final", "property", "sequence", "string", "void", "interface", "modport", "package", "class",
        "covergroup", "constraint", "pullup", "pulldown", "tri0", "tri1", "trireg", "specify", "endspecify"};
    return k;
}

long eval_simple(const std::vector<Tok>& t) {
    // Only plain decimal numbers; anything else -> fail
    if (t.size() == 1 && t[0].kind == Tok::Num) {
        char* e = nullptr;
        long v = std::strtol(t[0].text.c_str(), &e, 10);
        if (e && *e == 0) return v;
    }
    if (t.size() == 2 && t[0].text == "-" && t[1].kind == Tok::Num) return -std::atol(t[1].text.c_str());
    return LONG_MIN;
}

// Parse "[msb:lsb]" at tokens[i]; returns width or -1, advances i past it.
int parse_range(const std::vector<Tok>& t, size_t& i) {
    if (i >= t.size() || t[i].text != "[") return 1;
    std::vector<Tok> msb, lsb;
    bool colon = false;
    int depth = 0;
    ++i;
    for (; i < t.size(); ++i) {
        if (t[i].text == "[") ++depth;
        if (t[i].text == "]") {
            if (depth == 0) break;
            --depth;
        }
        if (t[i].text == ":" && depth == 0) {
            colon = true;
            continue;
        }
        (colon ? lsb : msb).push_back(t[i]);
    }
    ++i;  // past ]
    long a = eval_simple(msb), b = eval_simple(lsb);
    if (!colon || a == LONG_MIN || b == LONG_MIN) return -1;
    return static_cast<int>(std::labs(a - b) + 1);
}

}  // namespace

std::vector<std::string> VerilogDB::scan_file(const fs::path& file) {
    std::vector<std::string> defined;
    if (auto text = read_file(file)) scan_text(*text, file, &defined);
    return defined;
}

void VerilogDB::scan_text(const std::string& text, const fs::path& file, std::vector<std::string>* defined) {
    auto t = tokenize(text);
    const auto& kw = keywords();
    size_t i = 0;
    while (i < t.size()) {
        if (!(t[i].kind == Tok::Ident && (t[i].text == "module" || t[i].text == "macromodule"))) {
            ++i;
            continue;
        }
        ++i;
        if (i < t.size() && (t[i].text == "automatic" || t[i].text == "static")) ++i;
        if (i >= t.size() || t[i].kind != Tok::Ident) continue;
        ScannedModule m;
        m.name = t[i].text;
        m.file = file;
        ++i;
        // skip package imports and parameter port list
        while (i < t.size() && t[i].text == "import") {
            while (i < t.size() && t[i].text != ";") ++i;
            ++i;
        }
        if (i < t.size() && t[i].text == "#") {
            ++i;
            int depth = 0;
            for (; i < t.size(); ++i) {
                if (t[i].text == "(") ++depth;
                if (t[i].text == ")" && --depth == 0) {
                    ++i;
                    break;
                }
            }
        }
        // port list
        std::map<std::string, size_t> port_idx;
        auto add_port = [&](const std::string& name, const std::string& dir, int width) {
            auto it = port_idx.find(name);
            if (it == port_idx.end()) {
                port_idx[name] = m.ports.size();
                m.ports.push_back({name, dir, width});
            } else if (!dir.empty()) {
                m.ports[it->second].dir = dir;
                m.ports[it->second].width = width;
            }
        };
        if (i < t.size() && t[i].text == "(") {
            ++i;
            std::string dir;
            int width = 1;
            int depth = 0;
            while (i < t.size()) {
                const std::string& x = t[i].text;
                if (x == "(" || x == "{") ++depth;
                if (x == ")" || x == "}") {
                    if (depth == 0) {
                        ++i;
                        break;
                    }
                    --depth;
                }
                if (depth == 0) {
                    if (x == "input" || x == "output" || x == "inout") {
                        dir = x;
                        width = 1;
                    } else if (x == "[") {
                        width = parse_range(t, i);
                        continue;
                    } else if (t[i].kind == Tok::Ident && !kw.count(x) && i + 1 < t.size() &&
                               (t[i + 1].text == "," || t[i + 1].text == ")" || t[i + 1].text == "[" ||
                                t[i + 1].text == "=")) {
                        add_port(x, dir, dir.empty() ? -1 : width);
                    }
                }
                ++i;
            }
        }
        // body
        int depth = 0;
        size_t stmt_start = i;
        while (i < t.size() && t[i].text != "endmodule") {
            const std::string& x = t[i].text;
            // non-ANSI port declarations
            if ((x == "input" || x == "output" || x == "inout") && depth == 0) {
                std::string dir = x;
                ++i;
                while (i < t.size() && t[i].kind == Tok::Ident && kw.count(t[i].text)) ++i;  // wire/reg/signed
                int width = parse_range(t, i);
                while (i < t.size() && t[i].text != ";" && t[i].text != ")") {
                    if (t[i].kind == Tok::Ident && !kw.count(t[i].text) && port_idx.count(t[i].text))
                        add_port(t[i].text, dir, width);
                    ++i;
                }
                continue;
            }
            if (x == "begin" || x == "end" || x == ";" || x == "generate" || x == "endgenerate" || x == "else" ||
                x == ":") {
                stmt_start = i + 1;
                // "begin : label" / "end : label": the statement starts after the label
                if (x == ":" && i > 0 && (t[i - 1].text == "begin" || t[i - 1].text == "end")) stmt_start = i + 2;
                ++i;
                continue;
            }
            // Instantiation: TYPE [#(...)] NAME [range] (
            if (i == stmt_start && t[i].kind == Tok::Ident && !kw.count(x) && x[0] != '$') {
                size_t j = i + 1;
                if (j < t.size() && t[j].text == "#") {
                    ++j;
                    if (j < t.size() && t[j].text == "(") {
                        int d = 0;
                        for (; j < t.size(); ++j) {
                            if (t[j].text == "(") ++d;
                            if (t[j].text == ")" && --d == 0) {
                                ++j;
                                break;
                            }
                        }
                    } else {
                        ++j;  // #5 style
                    }
                }
                if (j < t.size() && t[j].kind == Tok::Ident && !kw.count(t[j].text)) {
                    ++j;
                    if (j < t.size() && t[j].text == "[") parse_range(t, j);
                    if (j < t.size() && t[j].text == "(") m.instantiates.insert(x);
                } else if (j < t.size() && t[j].text == "(" && j > i + 1) {
                    m.instantiates.insert(x);  // unnamed instance with parameters
                }
            }
            if (x == "(") ++depth;
            if (x == ")") --depth;
            ++i;
        }
        ++i;  // endmodule
        if (defined) defined->push_back(m.name);
        auto it = modules.find(m.name);
        if (it != modules.end()) {
            duplicates.push_back("module " + m.name + " is defined in both " + it->second.file.string() + " and " +
                                 file.string());
            continue;
        }
        modules.emplace(m.name, std::move(m));
    }
}

std::vector<std::string> VerilogDB::roots() const {
    std::set<std::string> used;
    for (auto& [n, m] : modules)
        for (auto& x : m.instantiates)
            if (x != n) used.insert(x);
    std::vector<std::string> r;
    for (auto& [n, m] : modules)
        if (!used.count(n)) r.push_back(n);
    return r;
}

std::set<std::string> VerilogDB::undefined() const {
    std::set<std::string> u;
    for (auto& [n, m] : modules)
        for (auto& x : m.instantiates)
            if (!modules.count(x)) u.insert(x);
    return u;
}

std::set<std::string> VerilogDB::undefined_from(const std::string& top) const {
    std::set<std::string> seen, u;
    std::function<void(const std::string&)> walk = [&](const std::string& n) {
        if (!seen.insert(n).second) return;
        auto it = modules.find(n);
        if (it == modules.end()) {
            u.insert(n);
            return;
        }
        for (auto& x : it->second.instantiates) walk(x);
    };
    walk(top);
    return u;
}

}  // namespace vb

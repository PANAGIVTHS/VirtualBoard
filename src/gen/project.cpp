#include "gen/project.h"

#include <algorithm>
#include <regex>
#include <set>

#include "common/third_party_toml.h"

namespace vb {

static std::vector<std::string> toml_strs(const toml::node* n) {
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

std::optional<ProjectConfig> ProjectConfig::load(const fs::path& file, std::string* err) {
    auto text = read_file(file);
    if (!text) {
        if (err) *err = "cannot read " + file.string();
        return std::nullopt;
    }
    toml::table t;
    try {
        t = toml::parse(*text);
    } catch (const toml::parse_error& e) {
        if (err)
            *err = file.string() + ":" + std::to_string(e.source().begin.line) + ": " + std::string(e.description());
        return std::nullopt;
    }
    ProjectConfig c;
    c.top = t["top"].value_or(std::string());
    c.board = t["board"].value_or(std::string());
    c.sources = toml_strs(t.get("sources"));
    c.exclude = toml_strs(t.get("exclude"));
    c.xdc = toml_strs(t.get("xdc"));
    c.verilator_args = toml_strs(t.get("verilator_args"));
    c.defines = toml_strs(t.get("defines"));
    c.primitives = toml_strs(t.get("primitives"));
    if (auto w = t["wire"].as_table())
        for (auto& [k, v] : *w)
            if (auto s = v.value<std::string>()) c.wire[std::string(k.str())] = *s;
    if (auto v = t["vga"].as_table()) c.vga_mode = (*v)["mode"].value_or(std::string());
    return c;
}

bool Project::add_source(const fs::path& f) {
    std::error_code ec;
    for (auto& s : sources)
        if (fs::equivalent(s, f, ec)) return false;
    size_t before = db.duplicates.size();
    auto defined = db.scan_file(f);
    if (defined.empty() || db.duplicates.size() - before == defined.size()) return false;
    sources.push_back(f);
    include_dirs.push_back(f.parent_path());
    return true;
}

bool is_excluded_file(const fs::path& rel, const std::vector<std::string>& extra) {
    std::string name = rel.filename().string();
    std::string lname = lower(name);
    std::string stem = lower(rel.stem().string());
    // testbenches by name
    if (stem.find("_tb") != std::string::npos || starts_with(stem, "tb_") || stem == "tb" ||
        ends_with(stem, "_test") || ends_with(stem, "testbench"))
        return true;
    // Vivado-generated netlists and stubs
    for (const char* suf : {"_stub", "_sim_netlist", "_funcsim", "_timesim"})
        if (ends_with(stem, suf)) return true;
    std::string relstr = rel.generic_string();
    // vboard's own add-on folders are not design sources (stand-ins are used only when needed)
    if (starts_with(relstr, "vboard/primitives/") || starts_with(relstr, "vboard/boards/")) return true;
    for (auto& part : rel.parent_path()) {
        std::string p = lower(part.string());
        if (p.empty()) continue;
        if (p[0] == '.') return true;  // .git, .vboard, .Xil ...
        for (const char* suf : {".runs", ".sim", ".cache", ".hw", ".ip_user_files", ".xpr"})
            if (ends_with(p, suf)) return true;
        if (p == "testbench" || p == "testbenches" || p == "tb" || p == "sim" || p == "build") return true;
    }
    for (auto& e : extra) {
        if (glob_match(e, name) || glob_match(e, relstr) || starts_with(relstr, e + "/") || relstr == e) return true;
        for (auto& part : rel.parent_path())
            if (part.string() == e || glob_match(e, part.string())) return true;
    }
    return false;
}

static void collect(const fs::path& root, const fs::path& start, const std::vector<std::string>& exclude,
                    std::vector<fs::path>& hdl, std::vector<fs::path>& xdc, std::set<fs::path>& incdirs) {
    std::error_code ec;
    auto handle = [&](const fs::path& p) {
        auto ext = lower(p.extension().string());
        fs::path rel = fs::relative(p, root, ec);
        if (rel.empty()) rel = p.filename();
        if (ext == ".xdc") {
            if (!is_excluded_file(rel, exclude)) xdc.push_back(p);
            return;
        }
        if (ext == ".vh" || ext == ".svh") {
            incdirs.insert(p.parent_path());
            return;
        }
        if (ext != ".v" && ext != ".sv") return;
        if (is_excluded_file(rel, exclude)) return;
        hdl.push_back(p);
        incdirs.insert(p.parent_path());
    };
    if (fs::is_regular_file(start, ec)) {
        handle(start);
        return;
    }
    fs::recursive_directory_iterator it(start, fs::directory_options::skip_permission_denied, ec), end;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        if (it->is_directory(ec)) {
            std::string n = it->path().filename().string();
            fs::path rel = fs::relative(it->path(), root, ec);
            if (!n.empty() && n[0] == '.') it.disable_recursion_pending();
            for (const char* suf : {".runs", ".sim", ".cache", ".hw", ".ip_user_files"})
                if (ends_with(lower(n), suf)) it.disable_recursion_pending();
            for (auto& e : exclude)
                if (n == e || rel.generic_string() == e || glob_match(e, n)) it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec)) handle(it->path());
    }
}

std::optional<Project> discover_project(const fs::path& dir, const std::string& top_override, std::string* err) {
    std::error_code ec;
    Project p;
    p.root = fs::weakly_canonical(fs::absolute(dir), ec);
    if (!fs::is_directory(p.root, ec)) {
        if (err) *err = "not a directory: " + dir.string();
        return std::nullopt;
    }
    fs::path cfgfile = p.root / "vboard.toml";
    if (fs::exists(cfgfile, ec)) {
        std::string e;
        auto c = ProjectConfig::load(cfgfile, &e);
        if (!c) {
            if (err) *err = e;
            return std::nullopt;
        }
        p.cfg = *c;
        p.has_config = true;
    }

    std::vector<fs::path> hdl, xdc;
    std::set<fs::path> incdirs;
    if (p.cfg.sources.empty()) {
        collect(p.root, p.root, p.cfg.exclude, hdl, xdc, incdirs);
    } else {
        for (auto& s : p.cfg.sources) collect(p.root, p.root / s, p.cfg.exclude, hdl, xdc, incdirs);
        // XDC files may live outside the source dirs
        if (p.cfg.xdc.empty()) {
            std::vector<fs::path> h2;
            std::set<fs::path> i2;
            xdc.clear();
            collect(p.root, p.root, p.cfg.exclude, h2, xdc, i2);
        }
    }
    if (!p.cfg.xdc.empty()) {
        xdc.clear();
        for (auto& x : p.cfg.xdc) xdc.push_back(p.root / x);
    }
    if (xdc.empty()) {
        // No constraints among the sources: Vivado keeps a copy of the constraints it used in
        // <proj>.runs/<run>/.Xil/*_propImpl.xdc (and sometimes the original XDC lives outside the
        // repository), so use that copy.
        fs::recursive_directory_iterator it(p.root, fs::directory_options::skip_permission_denied, ec), end;
        for (; it != end; it.increment(ec)) {
            if (ec) break;
            if (it->is_regular_file(ec) && lower(it->path().extension().string()) == ".xdc") {
                auto t = read_file(it->path());
                if (t && t->find("PACKAGE_PIN") != std::string::npos) xdc.push_back(it->path());
            }
        }
        // Prefer implementation copies; several runs usually hold the same constraints.
        std::vector<fs::path> impl;
        for (auto& x : xdc)
            if (x.string().find("impl") != std::string::npos) impl.push_back(x);
        if (!impl.empty()) xdc = {impl.front()};
        else if (!xdc.empty()) xdc = {xdc.front()};
        if (!xdc.empty())
            p.warnings.push_back("no constraints file among the sources; using Vivado's copy " +
                                 fs::relative(xdc.front(), p.root, ec).string());
    }
    std::sort(hdl.begin(), hdl.end());
    std::sort(xdc.begin(), xdc.end());
    hdl.erase(std::unique(hdl.begin(), hdl.end()), hdl.end());

    for (auto& f : hdl) {
        size_t dups_before = p.db.duplicates.size();
        auto defined = p.db.scan_file(f);
        bool all_dup = !defined.empty() && p.db.duplicates.size() - dups_before == defined.size();
        if (all_dup) p.skipped.push_back(f);
        else p.sources.push_back(f);
    }
    for (auto& d : p.db.duplicates) p.warnings.push_back(d + " (keeping the first)");
    p.include_dirs.assign(incdirs.begin(), incdirs.end());

    for (auto& x : xdc) {
        auto text = read_file(x);
        if (!text) {
            p.warnings.push_back("cannot read " + x.string());
            continue;
        }
        p.xdc_files.push_back(x);
        p.xdc.parse(*text, fs::relative(x, p.root, ec).string());
    }

    if (p.sources.empty()) {
        if (err) *err = "no Verilog sources (*.v, *.sv) found under " + p.root.string();
        return std::nullopt;
    }

    // Top module
    if (!top_override.empty()) {
        p.top = top_override;
        p.top_reason = "--top";
    } else if (!p.cfg.top.empty()) {
        p.top = p.cfg.top;
        p.top_reason = "vboard.toml";
    } else {
        auto roots = p.db.roots();
        if (roots.size() == 1) {
            p.top = roots[0];
            p.top_reason = "only module not instantiated by another";
        } else if (!roots.empty()) {
            // Prefer the root whose ports best match the XDC's constrained ports.
            std::set<std::string> xports;
            for (auto& [b, pin] : p.xdc.pins) xports.insert(b.port);
            int best = -1;
            bool tie = false;
            for (auto& r : roots) {
                int score = 0;
                for (auto& port : p.db.modules.at(r).ports) score += xports.count(port.name) ? 1 : 0;
                if (score > best) {
                    best = score;
                    p.top = r;
                    tie = false;
                } else if (score == best) {
                    tie = true;
                }
            }
            if (tie || best <= 0) {
                std::string list;
                for (auto& r : roots) list += " " + r;
                if (err) *err = "cannot pick the top module; candidates:" + list + " (use --top or vboard.toml)";
                return std::nullopt;
            }
            p.top_reason = "root module whose ports match the XDC";
        }
    }
    if (!p.db.modules.count(p.top)) {
        if (err) *err = "top module '" + p.top + "' not found in the sources";
        return std::nullopt;
    }
    return p;
}

void resolve_missing_modules(Project& proj, const std::set<std::string>& skip) {
    std::error_code ec;
    // Search roots: the project's parent, grandparent (stopping at a repository root).
    std::vector<fs::path> roots;
    fs::path d = proj.root;
    for (int up = 0; up < 2 && d.has_parent_path() && d.parent_path() != d; ++up) {
        if (fs::exists(d / ".git", ec)) break;
        d = d.parent_path();
        roots.push_back(d);
    }
    if (roots.empty()) return;
    // Index candidate files once (cheap text search for "module <name>").
    std::vector<fs::path> files;
    for (auto& r : roots) {
        fs::recursive_directory_iterator it(r, fs::directory_options::skip_permission_denied, ec), end;
        for (; it != end; it.increment(ec)) {
            if (ec) break;
            if (it->is_directory(ec)) {
                std::string n = it->path().filename().string();
                if (!n.empty() && n[0] == '.') it.disable_recursion_pending();
                for (const char* suf : {".runs", ".sim", ".cache", ".hw", ".ip_user_files"})
                    if (ends_with(lower(n), suf)) it.disable_recursion_pending();
                continue;
            }
            auto ext = lower(it->path().extension().string());
            if ((ext == ".v" || ext == ".sv") && !is_excluded_file(fs::relative(it->path(), r, ec), {}))
                files.push_back(it->path());
        }
        if (files.size() > 5000) break;
    }
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    for (int round = 0; round < 8; ++round) {
        bool added = false;
        for (auto& m : proj.db.undefined_from(proj.top)) {
            if (skip.count(m)) continue;
            // Prefer the closest folder (shortest relative path from the project).
            fs::path best;
            size_t best_len = SIZE_MAX;
            for (auto& f : files) {
                auto t = read_file(f);
                if (!t || t->find(m) == std::string::npos) continue;
                VerilogDB tmp;
                tmp.scan_text(*t, f);
                if (!tmp.modules.count(m)) continue;
                size_t len = fs::relative(f, proj.root, ec).string().size();
                if (len < best_len) {
                    best_len = len;
                    best = f;
                }
            }
            if (!best.empty() && proj.add_source(best)) {
                proj.notes.push_back("module " + m + " taken from " + fs::relative(best, proj.root, ec).string());
                added = true;
            }
        }
        if (!added) break;
    }
}

fs::path prepare_run_dir(const Project& proj, const fs::path& run_dir, std::vector<std::string>* notes) {
    std::error_code ec;
    // 1. file names used by $readmemh / $readmemb
    static const std::regex re(R"re(\$readmem[hb]\s*\(\s*"([^"]+)")re");
    std::set<std::string> wanted;
    for (auto& src : proj.sources)
        if (auto t = read_file(src))
            for (auto it = std::sregex_iterator(t->begin(), t->end(), re); it != std::sregex_iterator(); ++it)
                wanted.insert((*it)[1]);
    // 2. which of them don't resolve from the project root
    std::map<std::string, fs::path> links;  // name (relative path as written) -> file
    for (auto& w : wanted) {
        fs::path wp(w);
        if (wp.is_absolute() || fs::exists(proj.root / wp, ec)) continue;
        std::vector<fs::path> found;
        fs::recursive_directory_iterator it(proj.root, fs::directory_options::skip_permission_denied, ec), end;
        for (; it != end; it.increment(ec)) {
            if (ec) break;
            if (it->is_directory(ec)) {
                std::string n = it->path().filename().string();
                if (!n.empty() && n[0] == '.') it.disable_recursion_pending();
                continue;
            }
            if (it->path().filename() == wp.filename()) found.push_back(it->path());
        }
        std::sort(found.begin(), found.end());
        if (found.empty()) {
            if (notes) notes->push_back("$readmem file \"" + w + "\" not found in the project; the memory stays empty");
            continue;
        }
        links[w] = found.front();
        if (notes)
            notes->push_back("$readmem \"" + w + "\" -> " + fs::relative(found.front(), proj.root, ec).string() +
                             (found.size() > 1 ? " (" + std::to_string(found.size()) + " candidates, using the first)" : ""));
    }
    if (links.empty()) return proj.root;
    // 3. run directory: links to every top-level entry of the project, plus the memory files
    fs::remove_all(run_dir, ec);
    fs::create_directories(run_dir, ec);
    for (auto& e : fs::directory_iterator(proj.root, ec))
        fs::create_symlink(e.path(), run_dir / e.path().filename(), ec);
    for (auto& [name, file] : links) {
        fs::path dst = run_dir / name;
        fs::create_directories(dst.parent_path(), ec);
        fs::remove(dst, ec);
        fs::create_symlink(file, dst, ec);
    }
    return run_dir;
}

}  // namespace vb

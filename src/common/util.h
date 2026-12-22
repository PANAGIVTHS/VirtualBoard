// Small string / file / logging helpers shared by the CLI and the runtime.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vb {

namespace fs = std::filesystem;

std::string trim(std::string_view s);
std::string lower(std::string_view s);
std::vector<std::string> split_ws(std::string_view s);
std::vector<std::string> split(std::string_view s, char sep);
bool starts_with(std::string_view s, std::string_view prefix);
bool ends_with(std::string_view s, std::string_view suffix);
bool iequals(std::string_view a, std::string_view b);

// Shell-style wildcard match ('*' and '?'), case sensitive.
bool glob_match(std::string_view pattern, std::string_view text);

std::optional<std::string> read_file(const fs::path& p);
bool write_file(const fs::path& p, const std::string& content);
// Writes only when the content differs, so make-based builds don't rebuild needlessly.
bool write_file_if_changed(const fs::path& p, const std::string& content);

uint64_t fnv1a(std::string_view data, uint64_t h = 1469598103934665603ull);
std::string hex64(uint64_t v);

// Quote a string for a POSIX shell.
std::string shell_quote(const std::string& s);

// Logging. Messages go to stderr with a "vboard:" prefix.
void set_quiet(bool q);
void info(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void error(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
std::string strprintf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

}  // namespace vb

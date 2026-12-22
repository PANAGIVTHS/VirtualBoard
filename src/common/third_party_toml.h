// Single entry point for toml++ so every translation unit uses the same configuration.
// The implementation is compiled once, in toml_impl.cpp.
#pragma once
#ifndef TOML_HEADER_ONLY
#define TOML_HEADER_ONLY 0
#endif
#include <toml.hpp>

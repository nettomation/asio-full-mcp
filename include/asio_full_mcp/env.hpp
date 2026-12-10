// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

// ============================================================================
// Reading settings from the environment
//
// All tunables of the server and its plugins are environment variables
// (see the table in docs/configuration.md). These helpers parse them the same way
// everywhere: an unset, empty or invalid value means "use the default".
// ============================================================================

// Integer setting; `fallback` if unset, not a whole number, or below `min_value`.
inline long env_long(const char* name, long fallback, long min_value) {
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback;
    char* end = nullptr;
    long parsed = std::strtol(v, &end, 10);
    return (end && *end == '\0' && parsed >= min_value) ? parsed : fallback;
}

// On/off setting: true only for the exact value "1".
inline bool env_flag(const char* name) {
    const char* v = std::getenv(name);
    return v && std::string_view(v) == "1";
}

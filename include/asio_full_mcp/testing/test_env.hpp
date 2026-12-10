// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdlib>

// ============================================================================
// Setting and removing environment variables in tests, on every platform
//
// POSIX has setenv()/unsetenv(); MSVC has neither, but _putenv_s(), where an
// empty value removes the variable. Both update what std::getenv() sees.
//   test_env::set("MCP_STATS", "0");              // overwrite
//   test_env::set("MCP_INIT_MAX_PER_MINUTE", "1000", false);  // keep an existing value
//   test_env::unset("MCP_STATS");
// Values must not be empty (on Windows that would remove the variable).
// ============================================================================

namespace test_env {

inline void set(const char* name, const char* value, bool overwrite = true) {
#if defined(_WIN32)
    if (!overwrite && std::getenv(name) != nullptr) return;
    _putenv_s(name, value);
#else
    ::setenv(name, value, overwrite ? 1 : 0);
#endif
}

inline void unset(const char* name) {
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    ::unsetenv(name);
#endif
}

}  // namespace test_env

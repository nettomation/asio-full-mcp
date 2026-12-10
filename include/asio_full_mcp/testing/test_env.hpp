// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdlib>

// ============================================================================
// Setting and removing environment variables in tests, on every platform
//
// POSIX has setenv()/unsetenv(); MSVC has neither, but _putenv_s(), where an
// empty value removes the variable. Both update what std::getenv() sees.
//   asio_full_mcp::testing::set_env("MCP_STATS", "0");  // overwrite
//   asio_full_mcp::testing::set_env("MCP_INIT_MAX_PER_MINUTE", "1000", false);  // keep an existing value
//   asio_full_mcp::testing::unset_env("MCP_STATS");
// Values must not be empty (on Windows that would remove the variable).
// ============================================================================

namespace asio_full_mcp::testing {

inline void set_env(const char* name, const char* value, bool overwrite = true) {
#if defined(_WIN32)
    if (!overwrite && std::getenv(name) != nullptr) return;
    _putenv_s(name, value);
#else
    ::setenv(name, value, overwrite ? 1 : 0);
#endif
}

inline void unset_env(const char* name) {
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    ::unsetenv(name);
#endif
}

}  // namespace asio_full_mcp::testing

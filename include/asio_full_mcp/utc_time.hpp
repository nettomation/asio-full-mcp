// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <ctime>

// ============================================================================
// Calendar time in UTC, thread-safe on every platform
//
// std::gmtime() returns a pointer to one shared buffer (not thread-safe).
// POSIX offers gmtime_r(&t, &tm); MSVC has no gmtime_r but gmtime_s(&tm, &t)
// (Microsoft's variant: arguments swapped, returns an errno_t). Use this one
// helper instead of either, e.g.
//   const std::tm tm = utc_tm(std::time(nullptr));
//   std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S UTC", &tm);
// ============================================================================

inline std::tm utc_tm(std::time_t t) {
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    return tm;
}

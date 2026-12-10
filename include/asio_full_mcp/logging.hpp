// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

#include <array>
#include <string_view>

// ============================================================================
// Log levels of the MCP logging utility (notifications/message)
//
// The eight syslog severities of RFC 5424, in increasing order. A client
// picks a minimum level; tools log with ToolContext::log() and the library
// sends a message only when its level is at or above that minimum:
//   - 2025-11-25 and earlier: the session's level from `logging/setLevel`;
//     a session that never sent it gets no log messages;
//   - 2026-07-28: the request's _meta "io.modelcontextprotocol/logLevel";
//     a request without it gets no log messages (spec MUST).
// ============================================================================

enum class LogLevel { debug, info, notice, warning, error, critical, alert, emergency };

namespace mcp_logging {

inline constexpr std::array<std::string_view, 8> kLevelNames = {
    "debug", "info", "notice", "warning", "error", "critical", "alert", "emergency"};

} // namespace mcp_logging

// The wire name of `level` ("debug" ... "emergency").
inline std::string log_level_name(LogLevel level) {
    return std::string(mcp_logging::kLevelNames[static_cast<std::size_t>(level)]);
}

// The level named `name` (exact lowercase wire name), or nullopt.
inline std::optional<LogLevel> parse_log_level(std::string_view name) {
    for (std::size_t i = 0; i < mcp_logging::kLevelNames.size(); ++i) {
        if (mcp_logging::kLevelNames[i] == name) return static_cast<LogLevel>(i);
    }
    return std::nullopt;
}

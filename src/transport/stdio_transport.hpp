// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Cross-Platform Non-Blocking STDIO Transport
// ============================================================================

net::awaitable<void> run_stdio_loop(McpServerState& state);

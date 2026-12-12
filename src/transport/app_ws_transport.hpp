// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/websocket_routes.hpp"

// ============================================================================
// Application WebSocket endpoints (asio_full_mcp/websocket_routes.hpp)
//
// The HTTP transport calls serve_app_websocket() for an upgrade request
// whose path is a registered WebSocket route. It runs the route's checks
// (same origin, connection limit, authorize) and either answers with the
// rejection (returns false, the stream is untouched and still owned by the
// caller) or calls `before_handoff`, takes the stream over, serves the
// connection until it ends and returns true.
// ============================================================================

template <typename AsyncStream>
net::awaitable<bool> serve_app_websocket(AsyncStream& stream, http::request<http::string_body>& req,
                                         McpServerState& state, std::shared_ptr<WebSocketRoute> route,
                                         std::string_view path, const std::function<void()>& before_handoff);

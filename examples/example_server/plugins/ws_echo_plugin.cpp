// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: "ws_echo" - an application WebSocket endpoint next to /mcp
//
// ws://127.0.0.1:8080/ws/echo answers every text message with "echo: " and
// the message (request/response, one answer per request).
// www/ws-echo.html is a page that uses it
// (MCP_STATIC_DIR=examples/example_server/www, then open
// http://127.0.0.1:8080/ws-echo.html).
// ============================================================================

namespace {

void register_ws_echo(McpServerState& state) {
    state.websocket_routes.register_route({
        .path = "/ws/echo",
        .handler = {
            .on_message = [](const WebSocketConnectionPtr& conn, std::string message,
                             bool is_text) -> net::awaitable<void> {
                if (is_text) conn->send_text("echo: " + message);
                co_return;
            },
        },
        .options = {.max_message_bytes = 4096},
    });
}

}  // namespace

REGISTER_MCP_PLUGIN("ws_echo", register_ws_echo);

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/server_state.hpp"
#include <boost/beast/websocket.hpp>

// ============================================================================
// WebSocket Transport
//
// Allows MCP JSON-RPC traffic to flow over a single persistent WebSocket
// connection (ws:// or wss://), established via an HTTP Upgrade request on
// the same /mcp endpoint used by the Streamable HTTP transport. Each text
// frame received is treated as one JSON-RPC request/notification; results,
// progress notifications, and list_changed notifications are all written
// back as outgoing text frames on the same connection.
//
// Admission (session cap, per-IP rate limit) is done by the HTTP transport
// before the upgrade; it passes in the session id it created, which this
// transport terminates when the connection ends.
// ============================================================================

// Takes ownership of an already-accepted (but not yet upgraded) plaintext
// HTTP connection whose initial request is a WebSocket upgrade, completes
// the handshake using the given request, and serves MCP traffic over it
// until the peer disconnects or the server shuts down.
net::awaitable<void> run_plain_ws_session(
    beast::tcp_stream stream,
    http::request<http::string_body> upgrade_req,
    McpServerState& state,
    std::string session_id
);

// TLS/WSS variant: completes the WebSocket handshake over an already
// TLS-handshaken ssl_stream and serves MCP traffic until disconnect/shutdown.
net::awaitable<void> run_tls_ws_session(
    beast::ssl_stream<beast::tcp_stream> stream,
    http::request<http::string_body> upgrade_req,
    McpServerState& state,
    std::string session_id
);

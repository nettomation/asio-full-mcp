// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/http_listener.hpp"

// ============================================================================
// HTTP transport (plain HTTP and HTTPS)
//
// Serves MCP "Streamable HTTP" at /mcp:
//   POST   /mcp  one JSON-RPC message -> JSON response, or a chunked SSE
//                stream for tools that report progress
//   GET    /mcp  long-lived SSE stream of server notifications
//   DELETE /mcp  end the session named in Mcp-Session-Id
// and also:
//   - session lifecycle: `initialize` creates a session (rate-limited,
//     capped by MCP_MAX_SESSIONS), other requests must send Mcp-Session-Id;
//   - WebSocket upgrades on /mcp, handed to ws_transport;
//   - any other path: pages registered by plugins (http_routes.hpp) or 404;
//   - first of all, DNS-rebinding protection: Host and Origin must name an
//     allowed host (host_validation.hpp), else 400/403;
//   - behind a trusted proxy: redirect/refuse requests that arrived over
//     plain HTTP (trusted_proxy.hpp);
//   - read/handshake deadlines and graceful shutdown of open connections.
//
// Files (all templated over the stream type, so plain TCP and TLS
// connections share the code):
//   http_transport.cpp     router: start at run_http_protocol_loop(), which
//                          reads each request and hands it to one handler
//   http_mcp_endpoint.cpp  /mcp handlers (handle_mcp_post, ...), session
//                          admission
//   http_sse.hpp/.cpp      chunked SSE framing, ToolCallReply
//   http_listener.cpp      accept loop, plain/TLS connections, TLS context
//   http_stream.hpp        helpers over the connection stream
//   http_response.hpp/.cpp response builders shared with the OAuth server
//                          and plugin pages
// ============================================================================

// Creates a configured TLS server context for the HTTPS listener.
ssl::context create_server_ssl_context(
    const std::string& cert_file,
    const std::string& key_file,
    const std::string& client_ca_file
);

// listen_loop(): public, asio_full_mcp/http_listener.hpp.


// Serves the requests of one connection until it closes. Returns true if
// the stream was handed off to the WebSocket transport, false otherwise.
// `before_handoff` runs right before the handoff: the stream is then moved
// from, so the caller must drop anything referring to it (its shutdown
// callback) and must not touch the stream afterwards. Defined for
// beast::tcp_stream and beast::ssl_stream<beast::tcp_stream>.
template <typename AsyncStream>
net::awaitable<bool> run_http_protocol_loop(
    AsyncStream& stream,
    beast::flat_buffer& buffer,
    McpServerState& state,
    const std::function<void()>& before_handoff
);

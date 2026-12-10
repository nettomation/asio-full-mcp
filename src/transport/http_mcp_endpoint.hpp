// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "http_stream.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// The MCP endpoint (/mcp) of the HTTP transport
//
// One handler per method; each writes exactly one response (or a stream)
// for one request and returns whether the connection may stay open:
//   POST   handle_mcp_post: session lifecycle, JSON-RPC dispatch, JSON or
//          SSE answer (tool calls that report progress or ask the user;
//          2026-07-28 subscriptions/listen, a long-lived SSE stream);
//   GET    handle_notification_stream: SSE stream of server notifications;
//   DELETE handle_mcp_delete: end the session named in Mcp-Session-Id.
// Plus admission of new sessions (rate limit, MCP_MAX_SESSIONS), shared with
// WebSocket upgrades. Defined in http_mcp_endpoint.cpp for PlainHttpStream
// and TlsHttpStream; the router (http_transport.cpp) calls them.
// ============================================================================

template <typename AsyncStream>
net::awaitable<bool> handle_mcp_post(AsyncStream& stream, const http::request<http::string_body>& req,
                                     McpServerState& state, bool keep_alive);

// Serves a long-lived GET /mcp as a chunked SSE stream of server-initiated
// notifications (e.g. notifications/tools/list_changed) for as long as the
// connection stays open or until shutdown. The connection closes afterwards.
// `session_id` (the request's Mcp-Session-Id, may be empty): if it names a
// live session, the stream also carries notifications/resources/updated for
// the URIs that session subscribed to (resources/subscribe).
template <typename AsyncStream>
net::awaitable<void> handle_notification_stream(AsyncStream& stream, unsigned int http_version,
                                                McpServerState& state, std::string session_id);

template <typename AsyncStream>
net::awaitable<bool> handle_mcp_delete(AsyncStream& stream, const http::request<http::string_body>& req,
                                       McpServerState& state, bool keep_alive);

// Admits a new MCP session (HTTP `initialize` or a WebSocket upgrade): per-IP
// and global rate limit first, then the MCP_MAX_SESSIONS cap. Returns the new
// session id, or "" after writing a 429/503 response (caller must close).
template <typename AsyncStream>
net::awaitable<std::string> admit_new_session(AsyncStream& stream, const http::request<http::string_body>& req,
                                              McpServerState& state, std::string protocol_version,
                                              json client_info);

// POST whose JSON-RPC method is "initialize" (cheap pre-check; the body is
// parsed properly in handle_mcp_post).
bool is_initialize(const http::request<http::string_body>& req);

// JSON-RPC error object (code -32000) as an HTTP error response.
HttpResponse mcp_error_response(unsigned int version, http::status status, bool keep_alive,
                                const std::string& message);

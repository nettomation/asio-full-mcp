// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "server_state.hpp"
#include "tool_registry.hpp"

// ============================================================================
// The MCP JSON-RPC dispatcher: one parsed request in, its response out
//
// Every transport (stdio, Streamable HTTP, WebSocket) hands each request to
// this function; calling it directly runs a request exactly as a client's
// would be run (argument validation against the tool's inputSchema, protocol
// revision checks, JSON-RPC errors), without a socket. Used by plugin tests
// (asio_full_mcp/testing/test_helpers.hpp: asio_full_mcp::testing::dispatch()) and by
// applications that bring their own transport.
//
// The callbacks are what a transport passes for the request: progress
// notifications, questions to the user (elicitation), notifications/message
// and other server-to-client requests (sampling, roots). Leave them empty
// when the client can't receive them.
// ============================================================================

// Dispatches one JSON-RPC request. Never throws: any exception from parsing
// helpers or tool handlers becomes a JSON-RPC error response.
net::awaitable<json> dispatch_mcp_request(
    const json& req,
    const McpServerState& state,
    ToolContext::ProgressCallback progress_cb = nullptr,
    std::string session_id = "",
    std::string bearer_token = "",
    ToolContext::ElicitCallback elicit_cb = nullptr,  // asks the user via the client; see rpc_session.hpp
    ToolContext::LogCallback log_cb = nullptr,        // sends notifications/message; see make_log_callback()
    ToolContext::ClientRequestCallback client_request_cb = nullptr   // sampling/roots; see make_client_request_callback()
);

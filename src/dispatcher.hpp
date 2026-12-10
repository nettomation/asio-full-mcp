// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/tool_registry.hpp"
#include "asio_full_mcp/dispatch.hpp"

#include <variant>

// ============================================================================
// MCP JSON-RPC dispatcher
//
// Turns one parsed JSON-RPC request into its response, independent of the
// transport: initialize, server/discover, ping, logging/setLevel, tools/list,
// tools/call, resources/list, resources/templates/list, resources/read,
// prompts/list, prompts/get. subscriptions/listen (2026-07-28) is a stream,
// served by the transports (subscriptions.hpp); here it is Method not found.
// tools/call validates the arguments against the tool's inputSchema
// (schema_validation.hpp) before running the handler.
//
// Two protocol eras per request (request_context.hpp): a request whose
// params._meta names "io.modelcontextprotocol/protocolVersion" 2026-07-28 is
// served from its _meta alone and its result gets resultType and
// _meta["io.modelcontextprotocol/serverInfo"]; an unknown revision there gets
// UnsupportedProtocolVersionError (-32022), a 2026-07-28 _meta without
// clientCapabilities Invalid params (-32602). Requests without it are answered
// exactly as before (2025-11-25 and earlier, session from `initialize`).
// server/discover answers both. initialize, ping and logging/setLevel are
// removed in 2026-07-28: a modern request for them gets Method not found
// (-32601; HTTP 404). A tool whose required_client_capabilities the
// client did not declare gets MissingRequiredClientCapabilityError (-32021),
// in both eras.
//
// Also the small JSON-RPC helpers the transports use (make_rpc_error,
// json_string_or).
// ============================================================================

json make_rpc_error(const json& id, int code, const std::string& message);

// Schema: `MISSING_REQUIRED_CLIENT_CAPABILITY = -32021`.
inline constexpr int kMissingRequiredClientCapabilityCode = -32021;

// MissingRequiredClientCapabilityError: data.requiredCapabilities = `missing`
// (a ClientCapabilities object), message as in the spec's example.
json missing_required_client_capability_error(const json& id, const json& missing);

// The checks a request passes before any handler runs, for every transport:
// its context (unsupported revision, malformed 2026-07-28 _meta; see
// request_context_parse.hpp) and, for tools/call to a known tool, the tool's
// required_client_capabilities against the declared ones. Returns the
// request's context, or the error response. dispatch_mcp_request() runs it
// first; the 2026-07-28 HTTP path also runs it before choosing between JSON
// and an event stream, so these errors always get their HTTP 400.
std::variant<RequestContext, json> check_mcp_request(const json& req, const McpServerState& state,
                                                     const std::string& session_id);

// String field of a JSON object, or `fallback` if `obj` is not an object, the
// key is missing, or the value is not a string. Unlike json::value() it never
// throws, so client-controlled input like {"method": 5} cannot escape as an
// exception.
std::string json_string_or(const json& obj, const char* key, std::string fallback = "");

// dispatch_mcp_request(): public, asio_full_mcp/dispatch.hpp.




// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "logging.hpp"

// ============================================================================
// RequestContext: what the server knows about the client for ONE request
//
// MCP 2026-07-28 moves everything `initialize` used to negotiate into each
// request's params._meta (schema RequestMetaObject):
//   "io.modelcontextprotocol/protocolVersion"    revision of this request
//   "io.modelcontextprotocol/clientCapabilities" capabilities for this request
//   "io.modelcontextprotocol/clientInfo"         client name/version (display only)
//   "io.modelcontextprotocol/logLevel"           opt-in to notifications/message
// and "Servers MUST NOT infer capabilities from prior requests". Legacy
// requests (2025-11-25 and earlier, no protocolVersion key) take the same
// fields from their session, i.e. from what `initialize` declared.
//
// The dispatcher builds one per request (parse_request_context, internal
// request_context_parse.hpp) and hands it to tool handlers via
// ToolContext::request(), so a plugin asks one object regardless of the
// revision. Later revision work (sessionless HTTP,
// subscriptions/listen, MRTR, per-request logging) reads the same fields.
// log_level is the minimum level of notifications/message for this request
// in both revisions: the _meta value (2026-07-28) or the session's
// `logging/setLevel` (older revisions).
// ============================================================================

struct RequestContext {
    // The revision this request is served under: the _meta value for modern
    // requests, otherwise the session's negotiated revision ("" if the
    // request has no session, e.g. a unit test without one).
    std::string protocol_version;
    // True for 2026-07-28 requests: stateless, served from _meta alone.
    bool modern = false;
    json client_capabilities = json::object();
    json client_info = nullptr;           // null if the client didn't say
    std::optional<LogLevel> log_level;     // absent = no notifications/message
    std::string session_id;               // transport session ("" if none)
};

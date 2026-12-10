// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/request_context.hpp"
#include "asio_full_mcp/session_manager.hpp"
#include "protocol_version.hpp"

#include <variant>

// ============================================================================
// Building a RequestContext (public asio_full_mcp/request_context.hpp) from
// a JSON-RPC request: the _meta keys of MCP 2026-07-28, or the session's
// `initialize` for older revisions. Used by the dispatcher and the
// transports; plugins only read the result (ToolContext::request()).
// ============================================================================

namespace mcp_meta {
inline constexpr const char* kProtocolVersion = "io.modelcontextprotocol/protocolVersion";
inline constexpr const char* kClientCapabilities = "io.modelcontextprotocol/clientCapabilities";
inline constexpr const char* kClientInfo = "io.modelcontextprotocol/clientInfo";
inline constexpr const char* kLogLevel = "io.modelcontextprotocol/logLevel";
inline constexpr const char* kServerInfo = "io.modelcontextprotocol/serverInfo";  // in results (ResultMetaObject)
} // namespace mcp_meta

// Schema: `UNSUPPORTED_PROTOCOL_VERSION = -32022`, error message as in the
// spec's example (basic/versioning, "Unsupported protocol version").
inline constexpr int kUnsupportedProtocolVersionCode = -32022;

// data of an UnsupportedProtocolVersionError: {"supported": [...], "requested": "..."}.
struct UnsupportedProtocolVersion {
    std::string requested;
};

// A 2026-07-28 request whose _meta lacks a required field or has it with the
// wrong type (spec basic, "Per-request protocol fields": "A request missing
// any required field is malformed; the server MUST reject it with JSON-RPC
// error code -32602 (Invalid params). On HTTP, the response status MUST be
// 400 Bad Request").
struct InvalidRequestMeta {
    std::string message;
};

using ParsedRequestContext = std::variant<RequestContext, UnsupportedProtocolVersion, InvalidRequestMeta>;

// The -32602 answer to a malformed 2026-07-28 _meta.
inline json invalid_request_meta_error(const json& id, const std::string& message) {
    return {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", {{"code", -32602}, {"message", "Invalid params: " + message}}}
    };
}

inline json unsupported_protocol_version_error(const json& id, const std::string& requested) {
    json supported = json::array();
    for (auto v : kAdvertisedProtocolVersions) supported.push_back(std::string(v));
    return {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", {
            {"code", kUnsupportedProtocolVersionCode},
            {"message", "Unsupported protocol version"},
            {"data", {{"supported", std::move(supported)}, {"requested", requested}}}
        }}
    };
}

// The request's params._meta object, or nullptr.
inline const json* request_meta(const json& req) {
    if (!req.is_object()) return nullptr;
    auto params = req.find("params");
    if (params == req.end() || !params->is_object()) return nullptr;
    auto meta = params->find("_meta");
    return (meta != params->end() && meta->is_object()) ? &*meta : nullptr;
}

// Builds the context of `req`:
//   - no "io.modelcontextprotocol/protocolVersion" in _meta, or a legacy
//     revision we speak there: legacy, fields from the session (unchanged
//     2025-11-25 behaviour);
//   - "2026-07-28": modern, fields from _meta only. clientCapabilities is
//     required ({} = "supports no optional capabilities"): missing or not an
//     object is InvalidRequestMeta; clientInfo and logLevel are optional
//     (a logLevel that is not one of the eight level names is
//     InvalidRequestMeta too);
//   - anything else (unknown or not a string): UnsupportedProtocolVersion.
// A request without _meta protocolVersion can't be told apart from a legacy
// one here; HTTP rejects it when its MCP-Protocol-Version header says
// 2026-07-28 (validate_request_metadata(), http_request_metadata.hpp).
inline ParsedRequestContext parse_request_context(
    const json& req, const SessionManager& sessions, const std::string& session_id) {
    RequestContext ctx;
    ctx.session_id = session_id;

    const json* meta = request_meta(req);
    const json* version = nullptr;
    if (meta) {
        auto it = meta->find(mcp_meta::kProtocolVersion);
        if (it != meta->end()) version = &*it;
    }
    if (version) {
        if (!version->is_string()) return UnsupportedProtocolVersion{version->dump()};
        const std::string v = version->get<std::string>();
        if (v == kModernProtocolVersion) {
            ctx.protocol_version = v;
            ctx.modern = true;
            auto c = meta->find(mcp_meta::kClientCapabilities);
            if (c == meta->end()) {
                return InvalidRequestMeta{"params._meta[\"" + std::string(mcp_meta::kClientCapabilities) +
                                          "\"] is required"};
            }
            if (!c->is_object()) {
                return InvalidRequestMeta{"params._meta[\"" + std::string(mcp_meta::kClientCapabilities) +
                                          "\"] must be an object"};
            }
            ctx.client_capabilities = *c;
            if (auto i = meta->find(mcp_meta::kClientInfo); i != meta->end() && i->is_object()) {
                ctx.client_info = *i;
            }
            if (auto l = meta->find(mcp_meta::kLogLevel); l != meta->end()) {
                ctx.log_level = l->is_string() ? parse_log_level(l->get<std::string>()) : std::nullopt;
                if (!ctx.log_level) {
                    return InvalidRequestMeta{"params._meta[\"" + std::string(mcp_meta::kLogLevel) +
                                              "\"] must be a log level (debug ... emergency)"};
                }
            }
            return ctx;
        }
        if (!is_supported_protocol_version(v)) return UnsupportedProtocolVersion{v};
        // A legacy revision named in _meta: served like any legacy request.
    }

    if (auto session = sessions.snapshot(session_id)) {
        ctx.protocol_version = session->protocol_version;
        ctx.client_capabilities = session->client_capabilities;
        ctx.client_info = session->client_info;
        ctx.log_level = session->log_level;  // from logging/setLevel
    }
    return ctx;
}

// The error response a request gets because of its context (unsupported
// revision, malformed 2026-07-28 _meta), or nullopt if `parsed` is usable.
inline std::optional<json> request_context_error(const json& id, const ParsedRequestContext& parsed) {
    if (auto* bad = std::get_if<UnsupportedProtocolVersion>(&parsed)) {
        // Spec (basic/versioning): "it MUST respond with an
        // UnsupportedProtocolVersionError listing the versions it does support".
        return unsupported_protocol_version_error(id, bad->requested);
    }
    if (auto* bad = std::get_if<InvalidRequestMeta>(&parsed)) return invalid_request_meta_error(id, bad->message);
    return std::nullopt;
}

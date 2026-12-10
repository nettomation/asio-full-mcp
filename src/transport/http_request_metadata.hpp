// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "dispatcher.hpp"
#include "oauth/crypto.hpp"
#include "protocol_version.hpp"
#include "request_context_parse.hpp"

// ============================================================================
// Request metadata headers of Streamable HTTP, revision 2026-07-28
//
// A 2026-07-28 POST mirrors body fields into headers so intermediaries can
// route without parsing JSON (spec basic/transports/streamable-http,
// "Request Metadata"):
//   MCP-Protocol-Version  = params._meta["io.modelcontextprotocol/protocolVersion"]
//   Mcp-Method            = method                      (all requests)
//   Mcp-Name              = params.name / params.uri    (tools/call, prompts/get,
//                                                        resources/read)
// "Servers that process the request body MUST reject requests where the
// values specified in the headers do not match": 400 + HeaderMismatch
// (-32020), also for a missing required header. A request without the
// _meta protocolVersion (or without _meta) is malformed instead: 400 +
// Invalid params (-32602). Mcp-Name may be sent as
// "=?base64?<standard base64>?=" and is decoded before comparing.
// Notifications are not checked beyond the version ("header requirements for
// notification POSTs are not defined by this revision").
// ============================================================================

inline constexpr std::string_view kMcpMethodHeader = "Mcp-Method";
inline constexpr std::string_view kMcpNameHeader = "Mcp-Name";
inline constexpr int kHeaderMismatchCode = -32020;

// The JSON-RPC id of `body` if it is a legal one, else null (for errors).
inline json rpc_id_or_null(const json& body) {
    if (!body.is_object()) return nullptr;
    auto it = body.find("id");
    return (it != body.end() && (it->is_string() || it->is_number())) ? *it : json(nullptr);
}

// params._meta protocol version of `body`: nullopt if absent, the dumped JSON
// if it is not a string.
inline std::optional<std::string> meta_protocol_version(const json& body) {
    const json* meta = request_meta(body);
    if (!meta) return std::nullopt;
    auto it = meta->find(mcp_meta::kProtocolVersion);
    if (it == meta->end()) return std::nullopt;
    return it->is_string() ? it->get<std::string>() : it->dump();
}

// True when `body` (plus its MCP-Protocol-Version header value, "" if none)
// is a 2026-07-28 request, i.e. is served without a session. Either source
// is enough; validate_request_metadata() then rejects any disagreement.
inline bool is_stateless_request(const json& body, std::string_view version_header) {
    return version_header == kModernProtocolVersion || meta_protocol_version(body) == kModernProtocolVersion;
}

// "=?base64?SGk=?=" -> "Hi"; plain values unchanged; nullopt if malformed.
inline std::optional<std::string> decode_header_value(std::string_view value) {
    constexpr std::string_view kPrefix = "=?base64?", kSuffix = "?=";
    if (value.size() < kPrefix.size() + kSuffix.size() || value.substr(0, kPrefix.size()) != kPrefix ||
        value.substr(value.size() - kSuffix.size()) != kSuffix) {
        return std::string(value);
    }
    std::string b64(value.substr(kPrefix.size(), value.size() - kPrefix.size() - kSuffix.size()));
    while (!b64.empty() && b64.back() == '=') b64.pop_back();  // base64url_decode takes no padding
    for (char& c : b64) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
        else if (c == '-' || c == '_') return std::nullopt;  // not standard base64
    }
    auto bytes = mcp_oauth::base64url_decode(b64);
    if (!bytes) return std::nullopt;
    return std::string(bytes->begin(), bytes->end());
}

// The HeaderMismatch (or, without _meta protocolVersion, Invalid params)
// error response for `body`, or nullopt if the headers match. `header(name)` returns the header value or nullopt if absent.
template <typename HeaderFn>
std::optional<json> validate_request_metadata(const json& body, HeaderFn header) {
    const json id = rpc_id_or_null(body);
    auto mismatch = [&id](std::string message) {
        return make_rpc_error(id, kHeaderMismatchCode, "Header mismatch: " + message);
    };
    const std::optional<std::string> version_header = header(kProtocolVersionHeader);
    const std::optional<std::string> meta_version = meta_protocol_version(body);
    if (!version_header) return mismatch("missing MCP-Protocol-Version header");
    if (!meta_version) {
        // A notification may omit _meta (nothing to compare it with). A
        // request without it is malformed rather than mismatched: -32602
        // (spec basic, "Per-request protocol fields"), still HTTP 400.
        if (!body.contains("id")) return std::nullopt;
        return invalid_request_meta_error(
            id, "params._meta[\"" + std::string(mcp_meta::kProtocolVersion) + "\"] is required");
    }
    if (*version_header != *meta_version) {
        return mismatch("MCP-Protocol-Version header value '" + version_header->substr(0, 40) +
                        "' does not match body value '" + meta_version->substr(0, 40) + "'");
    }
    if (!body.contains("id")) return std::nullopt;  // notification

    const std::string method = json_string_or(body, "method");
    const std::optional<std::string> method_header = header(kMcpMethodHeader);
    if (!method_header) return mismatch("missing Mcp-Method header");
    if (*method_header != method) {
        return mismatch("Mcp-Method header value '" + method_header->substr(0, 80) +
                        "' does not match body value '" + method.substr(0, 80) + "'");
    }
    const char* name_field = (method == "tools/call" || method == "prompts/get") ? "name"
                             : method == "resources/read"                        ? "uri"
                                                                                 : nullptr;
    if (!name_field) return std::nullopt;
    const std::string name = body.contains("params") ? json_string_or(body["params"], name_field) : "";
    const std::optional<std::string> name_header = header(kMcpNameHeader);
    if (!name_header) return mismatch("missing Mcp-Name header");
    const std::optional<std::string> decoded = decode_header_value(*name_header);
    if (!decoded) return mismatch("Mcp-Name header is not valid base64");
    if (*decoded != name) {
        return mismatch("Mcp-Name header value '" + decoded->substr(0, 80) + "' does not match body value '" +
                        name.substr(0, 80) + "'");
    }
    return std::nullopt;
}

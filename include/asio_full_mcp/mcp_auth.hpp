// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

struct McpServerState;

// ============================================================================
// Protecting /mcp with bearer tokens (OAuth 2.0 resource server)
//
// MCP authorization (spec 2025-06-18 and later): a client that calls /mcp
// without a valid token gets
//
//   401 Unauthorized
//   WWW-Authenticate: Bearer resource_metadata="<origin>/.well-known/oauth-protected-resource"
//
// reads that document (RFC 9728) to find the authorization server, signs the
// user in there, and retries with "Authorization: Bearer <access token>".
//
// Off by default: /mcp is open until a plugin calls enable_mcp_auth(). The
// core only checks tokens; issuing them (the authorization server: login
// page, /authorize, /token) is the plugin's job. Pages registered in
// http_routes are never protected by this.
// ============================================================================

struct McpAuthConfig {
    // True for a token the server accepts. Called on every /mcp request and
    // WebSocket upgrade from the I/O thread: keep it fast and non-blocking.
    std::function<bool(std::string_view token)> validate_token;

    // Issuer URL of the authorization server. Empty = this server itself, at
    // the origin the client used (e.g. https://mcp.example.com).
    std::string authorization_server;

    // Advertised in the metadata and in the 401 challenge (optional).
    std::vector<std::string> scopes_supported;

    // Human-readable name of the resource (optional).
    std::string resource_name;
};

// Turns protection on: stores `config` in `state` and serves the protected
// resource metadata at /.well-known/oauth-protected-resource and at
// /.well-known/oauth-protected-resource/mcp (the path-suffixed form that
// RFC 9728 clients try first). `config.validate_token` must be set.
void enable_mcp_auth(McpServerState& state, McpAuthConfig config);

// "scheme://host" the client used, for absolute URLs. Behind a trusted
// proxy (MCP_TRUST_PROXY) that is the public address; the host is filtered
// through safe_host().
std::string public_origin(const net::ip::address& peer,
                          const http::request<http::string_body>& req, bool tls);

// The RFC 9728 metadata document for the /mcp resource at `origin`.
json protected_resource_metadata(const McpAuthConfig& config, const std::string& origin);

// WWW-Authenticate value for a 401. With `token_sent`, adds
// error="invalid_token" so the client refreshes or signs in again.
std::string mcp_auth_challenge(const McpAuthConfig& config, const std::string& origin, bool token_sent);

// Checks the request's bearer token. True when protection is off.
bool mcp_request_authorized(const McpServerState& state, const http::request<http::string_body>& req);

// The complete 401 response for an unauthorized /mcp request.
http::response<http::string_body> make_mcp_unauthorized_response(
    const McpServerState& state, const http::request<http::string_body>& req,
    const net::ip::address& peer, bool tls, bool keep_alive);

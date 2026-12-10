// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/mcp_auth.hpp"
#include "asio_full_mcp/http_response.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "rpc_session.hpp"
#include "trusted_proxy.hpp"

namespace {

constexpr std::string_view kMetadataPath = "/.well-known/oauth-protected-resource";

net::awaitable<HttpResponse> serve_metadata(const McpServerState& state, const HttpRouteRequest& r) {
    if (r.req.method() != http::verb::get && r.req.method() != http::verb::head) {
        co_return method_not_allowed(r.req.version(), "GET, HEAD", "");
    }
    co_return json_response(r.req.version(), http::status::ok,
                            protected_resource_metadata(*state.mcp_auth, public_origin(r.peer, r.req, r.tls)),
                            Caching::public_5min);
}

} // namespace

void enable_mcp_auth(McpServerState& state, McpAuthConfig config) {
    if (!config.validate_token) throw std::invalid_argument("enable_mcp_auth: validate_token is required");
    state.mcp_auth = std::move(config);
    auto handler = [&state](const HttpRouteRequest& r) { return serve_metadata(state, r); };
    state.http_routes.register_route({.path = std::string(kMetadataPath), .handler = handler});
    state.http_routes.register_route({.path = std::string(kMetadataPath) + "/mcp", .handler = handler});
}

std::string public_origin(const net::ip::address& peer,
                          const http::request<http::string_body>& req, bool tls) {
    return std::string(client_used_https(peer, req, tls) ? "https://" : "http://") +
           safe_host(client_host(peer, req), "localhost");
}

json protected_resource_metadata(const McpAuthConfig& config, const std::string& origin) {
    json doc = {
        {"resource", origin + "/mcp"},
        {"authorization_servers", json::array({config.authorization_server.empty()
                                                   ? origin : config.authorization_server})},
        {"bearer_methods_supported", json::array({"header"})},
    };
    if (!config.scopes_supported.empty()) doc["scopes_supported"] = config.scopes_supported;
    if (!config.resource_name.empty()) doc["resource_name"] = config.resource_name;
    return doc;
}

std::string mcp_auth_challenge(const McpAuthConfig& config, const std::string& origin, bool token_sent) {
    std::string value = "Bearer resource_metadata=\"" + origin + std::string(kMetadataPath) + "\"";
    if (!config.scopes_supported.empty()) {
        std::string scopes;
        for (const auto& s : config.scopes_supported) scopes += (scopes.empty() ? "" : " ") + s;
        value += ", scope=\"" + scopes + "\"";
    }
    if (token_sent) value += ", error=\"invalid_token\"";
    return value;
}

bool mcp_request_authorized(const McpServerState& state, const http::request<http::string_body>& req) {
    if (!state.mcp_auth) return true;
    const std::string token = bearer_token_from(req);
    return !token.empty() && state.mcp_auth->validate_token(token);
}

HttpResponse make_mcp_unauthorized_response(
    const McpServerState& state, const http::request<http::string_body>& req,
    const net::ip::address& peer, bool tls, bool keep_alive) {
    const bool token_sent = req.find(http::field::authorization) != req.end();
    auto res = json_response(req.version(), http::status::unauthorized, json{
        {"error", token_sent ? "invalid_token" : "unauthorized"},
        {"error_description", token_sent ? "The access token is invalid or expired."
                                         : "This MCP server requires sign-in (OAuth bearer token)."},
    }, Caching::no_store);
    res.set(http::field::www_authenticate,
            mcp_auth_challenge(*state.mcp_auth, public_origin(peer, req, tls), token_sent));
    res.keep_alive(keep_alive);
    res.prepare_payload();
    return res;
}

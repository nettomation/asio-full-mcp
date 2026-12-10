// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "oauth/server.hpp"

// ============================================================================
// The compiled part of the core OAuth server: the functions the public
// asio_full_mcp/oauth_provider.hpp declares for plugins. Everything else
// (protocol, HTTP handlers, sign-in page) stays in the internal headers of
// src/oauth/.
// ============================================================================

namespace mcp_oauth {

std::optional<json> subject_from_access_token(const std::string& token, long long now) {
    auto claims = open_claims(token, "at", now);
    if (!claims) return std::nullopt;
    auto s = claims->find("s");
    if (s == claims->end() || !s->is_object()) return std::nullopt;
    return *s;
}

std::string new_demo_identity() { return random_id(); }

std::optional<json> signed_in_subject(const ToolContext& ctx) {
    if (ctx.bearer_token().empty()) return std::nullopt;
    return subject_from_access_token(ctx.bearer_token(), now_seconds());
}

// Serves the endpoints above for `provider` and protects /mcp with the
// access tokens they issue. Call once, from a plugin's registration
// function. Throws std::invalid_argument without scope, fields or verify.
void enable_oauth_server(McpServerState& state, OAuthProvider provider) {
    if (provider.scope.empty() || provider.fields.empty() || !provider.verify) {
        throw std::invalid_argument("enable_oauth_server: scope, fields and verify are required");
    }
    auto p = std::make_shared<const OAuthProvider>(std::move(provider));
    auto sync = [p](Response (*handler)(const OAuthProvider&, const HttpRouteRequest&)) {
        return [p, handler](const HttpRouteRequest& r) -> net::awaitable<Response> { co_return handler(*p, r); };
    };
    state.http_routes.register_route({.path = "/.well-known/oauth-authorization-server", .handler = sync(handle_metadata)});
    state.http_routes.register_route({
        .path = "/register",
        .handler = [](const HttpRouteRequest& r) -> net::awaitable<Response> { co_return handle_register(r); },
    });
    state.http_routes.register_route({.path = "/token", .handler = sync(handle_token)});
    state.http_routes.register_route({
        .path = "/authorize",
        .handler = [p](const HttpRouteRequest& r) { return handle_authorize(*p, r); },
    });

    enable_mcp_auth(state, McpAuthConfig{
        [p](std::string_view token) {
            auto subject = subject_from_access_token(std::string(token), now_seconds());
            return subject && (!p->accept_subject || p->accept_subject(*subject));
        },
        "", {p->scope}, p->display_name});
}

} // namespace mcp_oauth

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/oauth_provider.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/tool_registry.hpp"
#include "trusted_proxy.hpp"
#include "cimd.hpp"
#include "pages.hpp"
#include "protocol.hpp"

#include <map>

// ============================================================================
// OAuth 2.1 authorization server of the core: the HTTP handlers (internal)
//
// Plugins use the public asio_full_mcp/oauth_provider.hpp: they describe the
// sign-in in an OAuthProvider (scope, form fields, page texts, verify()) and
// call enable_oauth_server() (defined in oauth/server.cpp). That adds
//
//   GET  /.well-known/oauth-authorization-server   RFC 8414 metadata
//   POST /register                                 dynamic client registration
//                                                  (or a CIMD URL as client_id, oauth/cimd.hpp)
//   GET  /authorize                                sign-in page (the provider's fields)
//   POST /authorize                                provider.verify(form) -> code
//                                                  (demo=1: optional demo sign-in, DemoSignIn)
//   POST /token                                    code / refresh token -> tokens
//
// and turns on the core's /mcp protection (enable_mcp_auth) with the access
// tokens issued here. verify() returns a subject: a small JSON object the
// plugin needs later (an account id, or credentials for a cloud API). It is
// sealed into the tokens (MCP_OAUTH_TOKEN_KEY), and tool handlers get it back
// with signed_in_subject(ctx). The server stores nothing.
//
// One provider per server. The protocol rules are in oauth/protocol.hpp,
// the HTML in oauth/pages.hpp.
// ============================================================================

namespace mcp_oauth {

inline bool demo_available(const OAuthProvider& p) {
    return p.demo && p.demo->available && p.demo->subject && p.demo->available();
}

// Per client: new registrations per hour (30), and overall (1000).
inline RateLimiter& registration_limiter() {
    static RateLimiter instance(30, std::chrono::seconds(3600), 1000);
    return instance;
}

using Response = HttpResponse;

// 302 back to the MCP client, with the page security headers.
inline Response redirect_response(unsigned int version, const std::string& location) {
    auto res = redirect(version, http::status::found, location);
    set_security_headers(res);
    return res;
}

// "https://claude.ai/api/cb?x" -> "https://claude.ai" (scheme + authority).
inline std::string uri_origin(const std::string& uri) {
    const auto scheme_end = uri.find("://");
    if (scheme_end == std::string::npos) return "";
    const auto end = uri.find_first_of("/?", scheme_end + 3);
    return uri.substr(0, end);
}

inline std::string uri_host(const std::string& uri) {
    const std::string origin = uri_origin(uri);
    const auto pos = origin.find("://");
    return pos == std::string::npos ? origin : origin.substr(pos + 3);
}

// Credentials only over TLS, or from this machine (local testing).
inline bool secure_enough(const HttpRouteRequest& r) {
    return r.tls || r.peer.is_loopback();
}

// ---------------------------------------------------------------------------

inline Response handle_metadata(const OAuthProvider& p, const HttpRouteRequest& r) {
    if (r.req.method() != http::verb::get && r.req.method() != http::verb::head) {
        return method_not_allowed(r.req.version(), "GET");
    }
    return json_response(r.req.version(), http::status::ok,
                         authorization_server_metadata(public_origin(r.peer, r.req, r.tls), p.scope,
                                                       p.documentation_path), Caching::public_5min);
}

inline Response handle_register(const HttpRouteRequest& r) {
    const auto version = r.req.version();
    if (r.req.method() != http::verb::post) return method_not_allowed(version, "POST");
    if (r.req.body().size() > kMaxRequestBodyBytes) {
        return json_response(version, http::status::payload_too_large,
                             {{"error", "invalid_client_metadata"}, {"error_description", "Request too large."}},
                             Caching::no_store_pragma);
    }
    const auto decision = registration_limiter().check_and_record(client_key(r.peer, r.req));
    if (!decision.allowed) {
        auto res = json_response(version, http::status::too_many_requests,
                                 {{"error", "slow_down"}, {"error_description", "Too many registrations."}},
                                 Caching::no_store_pragma);
        res.set(http::field::retry_after, std::to_string(decision.retry_after.count()));
        return res;
    }
    auto result = register_client(json::parse(r.req.body(), nullptr, false), now_seconds());
    if (auto* error = std::get_if<OAuthError>(&result)) {
        return json_response(version, error->error == "server_error" ? http::status::internal_server_error
                                                                     : http::status::bad_request,
                             {{"error", error->error}, {"error_description", error->description}},
                             Caching::no_store_pragma);
    }
    return json_response(version, http::status::created, std::get<json>(result), Caching::no_store_pragma);
}

inline Response handle_token(const OAuthProvider& p, const HttpRouteRequest& r) {
    const auto version = r.req.version();
    if (r.req.method() != http::verb::post) return method_not_allowed(version, "POST");
    if (!secure_enough(r)) {
        return json_response(version, http::status::bad_request,
                             {{"error", "invalid_request"}, {"error_description", "HTTPS required."}},
                             Caching::no_store_pragma);
    }
    if (r.req.body().size() > kMaxRequestBodyBytes) {
        return json_response(version, http::status::payload_too_large,
                             {{"error", "invalid_request"}, {"error_description", "Request too large."}},
                             Caching::no_store_pragma);
    }
    const std::string& body = r.req.body();
    auto field = [&body](std::string_view key) { return form_field(body, key); };
    TokenResponse result = token_endpoint(field, field("client_id"), p.scope, now_seconds(), p.accept_subject);
    return json_response(version, result.status, result.body, Caching::no_store_pragma);
}

// Back to the client with an OAuth error (RFC 6749 4.1.2.1).
inline Response redirect_error(const HttpRouteRequest& r, const AuthorizeRequest& a, const OAuthError& e,
                               const std::string& origin) {
    return redirect_response(r.req.version(), add_query(a.redirect_uri, {
        {"error", e.error}, {"error_description", e.description}, {"state", a.state}, {"iss", origin}}));
}

inline Response authorize_page(const OAuthProvider& p, const HttpRouteRequest& r, http::status status,
                               const AuthorizeRequest& a, const AuthorizeCheck& check, std::string error) {
    SignInPageView view;
    view.fatal = check.fatal;
    if (check.client) view.client_name = check.client->name;
    view.client_host = uri_host(a.redirect_uri);
    if (auto url = parse_cimd_url(a.client_id)) {
        if (url->host != view.client_host) view.return_host = view.client_host;
        view.client_host = url->host;
    }
    view.error = std::move(error);
    view.demo_button = demo_available(p);
    view.hidden = {
        {"response_type", a.response_type}, {"client_id", a.client_id}, {"redirect_uri", a.redirect_uri},
        {"state", a.state}, {"scope", a.scope}, {"resource", a.resource},
        {"code_challenge", a.code_challenge}, {"code_challenge_method", a.code_challenge_method},
    };
    const bool keep_alive = status == http::status::ok;
    return page_response(r.req.version(), status, keep_alive, render_sign_in_page(p.texts, p.fields, view),
                         check.fatal.empty() ? uri_origin(a.redirect_uri) : "");
}

// Signed in: back to the client with a code for `subject`.
inline Response code_redirect(const OAuthProvider& p, const HttpRouteRequest& r, const AuthorizeRequest& a,
                              const AuthorizeCheck& check, const json& subject, const std::string& origin,
                              long long now) {
    auto code = issue_code(a, subject, now);
    if (!code) {
        return authorize_page(p, r, http::status::internal_server_error, a, check,
            "Server misconfiguration: MCP_OAUTH_TOKEN_KEY is not set. Contact the server administrator.");
    }
    return redirect_response(r.req.version(), add_query(a.redirect_uri,
                                                        {{"code", *code}, {"state", a.state}, {"iss", origin}}));
}

inline net::awaitable<Response> handle_authorize(const OAuthProvider& p, const HttpRouteRequest& r) {
    const auto& req = r.req;
    const bool is_post = req.method() == http::verb::post;
    if (!is_post && req.method() != http::verb::get) co_return method_not_allowed(req.version(), "GET, POST");
    if (req.body().size() > kMaxRequestBodyBytes) {
        SignInPageView too_large;
        too_large.fatal = "Request too large.";
        co_return page_response(req.version(), http::status::payload_too_large, false,
                                render_sign_in_page(p.texts, p.fields, too_large));
    }

    const std::string origin = public_origin(r.peer, req, r.tls);
    const std::string_view target = req.target();
    const std::string_view source = is_post ? std::string_view(req.body())
        : (target.find('?') == std::string_view::npos ? std::string_view() : target.substr(target.find('?') + 1));
    auto field = [source](std::string_view key) { return form_field(source, key); };
    const AuthorizeRequest a = parse_authorize_request(field);
    const long long now = now_seconds();
    std::optional<Client> client;
    std::string cimd_error;
    if (is_url_client_id(a.client_id)) {
        auto resolved = co_await resolve_cimd_client(a.client_id);
        if (auto* c = std::get_if<Client>(&resolved)) client = std::move(*c);
        else cimd_error = std::get<std::string>(resolved);
    } else {
        client = find_client(a.client_id, now);
    }
    AuthorizeCheck check = check_authorize_request(a, std::move(client), origin);
    if (!cimd_error.empty()) {
        check.fatal = "This app's client information (" + a.client_id.substr(0, 200) + ") can't be used: " +
                      cimd_error + ".";
    }

    if (!check.fatal.empty()) co_return authorize_page(p, r, http::status::bad_request, a, check, "");
    if (check.error) co_return redirect_error(r, a, *check.error, origin);
    if (!is_post) co_return authorize_page(p, r, http::status::ok, a, check, "");

    // Sign-in form submitted.
    if (!secure_enough(r)) {
        co_return authorize_page(p, r, http::status::forbidden, a, check,
                                 "Refusing credentials over plain HTTP. Use the server's https:// address.");
    }
    // "Try the demo" has its own limits (per client + global demo cap), so a
    // surge of demo visitors can't use up the global sign-in limit that real
    // accounts need, and vice versa.
    const bool demo_button = form_field(source, "demo") == "1";
    const auto decision = (demo_button ? demo_client_limiter() : sign_in_limiter())
                              .check_and_record(client_key(r.peer, req));
    if (!decision.allowed) {
        std::cerr << "[oauth] sign-in rate limit hit\n";  // no IP: logs hold no personal data
        auto res = authorize_page(p, r, http::status::too_many_requests, a, check,
            "Too many attempts. Try again in " + std::to_string(decision.retry_after.count()) + " seconds.");
        res.set(http::field::retry_after, std::to_string(decision.retry_after.count()));
        co_return res;
    }
    // "Try the demo": no form fields, the server mints the identity.
    if (demo_button) {
        if (!demo_available(p)) {
            co_return authorize_page(p, r, http::status::bad_request, a, check, "The demo is not available.");
        }
        const auto demo_decision = demo_sign_in_limiter().check_and_record("demo");
        if (!demo_decision.allowed) {
            std::cerr << "[oauth] demo sign-in limit hit\n";
            auto res = authorize_page(p, r, http::status::too_many_requests, a, check,
                "The demo is busy. Try again in " + std::to_string(demo_decision.retry_after.count()) + " seconds.");
            res.set(http::field::retry_after, std::to_string(demo_decision.retry_after.count()));
            co_return res;
        }
        co_return code_redirect(p, r, a, check, p.demo->subject(new_demo_identity()), origin, now);
    }
    SignInForm form;
    bool missing = false, too_long = false;
    for (const auto& f : p.fields) {
        std::string value = field(f.name);
        missing = missing || value.empty();
        too_long = too_long || value.size() > f.max_bytes;
        form[f.name] = std::move(value);
    }
    if (missing) co_return authorize_page(p, r, http::status::bad_request, a, check, p.texts.missing_fields);
    if (too_long) co_return authorize_page(p, r, http::status::bad_request, a, check, p.texts.too_long);

    SignInResult result = co_await p.verify(form);
    if (result.outcome == SignInOutcome::ok && !result.subject.is_object()) {
        std::cerr << "[oauth] provider returned a subject that is not a JSON object\n";
        result = SignInResult{SignInOutcome::unavailable, json::object(), ""};
    }
    switch (result.outcome) {
    case SignInOutcome::rejected:
        co_return authorize_page(p, r, http::status::bad_request, a, check,
                                 result.message.empty() ? p.texts.rejected : result.message);
    case SignInOutcome::unavailable:
        co_return authorize_page(p, r, http::status::service_unavailable, a, check,
                                 result.message.empty() ? p.texts.unavailable : result.message);
    case SignInOutcome::ok:
        break;
    }
    co_return code_redirect(p, r, a, check, result.subject, origin, now);
}

} // namespace mcp_oauth

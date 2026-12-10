// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "oauth/protocol.hpp"
#include "asio_full_mcp/testing/test_env.hpp"

#include <cstdlib>

// OAuth protocol rules of the core authorization server (oauth/protocol.hpp):
// redirect URIs, client registration, authorization request checks, the
// code and refresh grants, the subject round trip, and that the sealed token
// kinds can't stand in for each other.

using namespace mcp_oauth;

namespace {

// Sets a test-only MCP_OAUTH_TOKEN_KEY for the lifetime of the object.
struct TestKey {
    TestKey() { asio_full_mcp::testing::set_env("MCP_OAUTH_TOKEN_KEY", std::string(64, 'b').c_str()); }
    ~TestKey() { asio_full_mcp::testing::unset_env("MCP_OAUTH_TOKEN_KEY"); }
};

constexpr long long kNow = 1'800'000'000;
const std::string kOrigin = "https://srv.example";
const std::string kScope = "test-scope";
const json kSubject = {{"account", "user@example.invalid"}, {"n", 7}};
const std::string kRedirect = "https://app.example/callback";
// RFC 7636 appendix B example
const std::string kVerifier = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
const std::string kChallenge = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";

std::string register_test_client(std::vector<std::string> uris = {kRedirect}) {
    auto result = register_client(json{{"redirect_uris", uris}, {"client_name", "Test App"}}, kNow);
    REQUIRE(std::holds_alternative<json>(result));
    return std::get<json>(result)["client_id"].get<std::string>();
}

AuthorizeRequest authorize_request(const std::string& client_id) {
    return AuthorizeRequest{"code", client_id, kRedirect, "xyz", kScope, kOrigin + "/mcp", kChallenge, "S256"};
}

std::string code_for(const std::string& client_id, long long now = kNow) {
    auto code = issue_code(authorize_request(client_id), kSubject, now);
    REQUIRE(code.has_value());
    return *code;
}

// token_endpoint() with a fixed set of form fields.
TokenResponse token(const std::map<std::string, std::string>& form, const std::string& client_id, long long now = kNow) {
    auto field = [&form](std::string_view key) {
        auto it = form.find(std::string(key));
        return it == form.end() ? std::string() : it->second;
    };
    return token_endpoint(field, client_id, kScope, now);
}

} // namespace

TEST_CASE("OAuth: PKCE S256 matches RFC 7636") {
    REQUIRE_EQ(sha256_base64url(kVerifier), kChallenge);
    REQUIRE(valid_pkce_value(kVerifier));
    REQUIRE_FALSE(valid_pkce_value("short"));
    REQUIRE_FALSE(valid_pkce_value(std::string(43, '*')));
}

TEST_CASE("OAuth: redirect URI rules") {
    REQUIRE(acceptable_redirect_uri("https://claude.ai/api/mcp/auth_callback"));
    REQUIRE(acceptable_redirect_uri("http://localhost:33418/callback"));
    REQUIRE(acceptable_redirect_uri("http://127.0.0.1/cb"));
    REQUIRE(acceptable_redirect_uri("http://[::1]:9/cb"));
    REQUIRE_FALSE(acceptable_redirect_uri("http://example.com/cb"));          // plain http, not loopback
    REQUIRE_FALSE(acceptable_redirect_uri("http://localhost.evil.com/cb"));  // not really loopback
    REQUIRE_FALSE(acceptable_redirect_uri("https://a.example/cb#frag"));
    REQUIRE_FALSE(acceptable_redirect_uri("javascript:alert(1)"));
    REQUIRE_FALSE(acceptable_redirect_uri("https://"));
    REQUIRE_FALSE(acceptable_redirect_uri("https://a.example/x y"));
    REQUIRE_FALSE(acceptable_redirect_uri("myapp://cb"));

    // Exact match; loopback ignores the port (RFC 8252 7.3).
    const std::vector<std::string> reg = {"https://app.example/cb", "http://127.0.0.1:1000/cb"};
    REQUIRE(redirect_uri_registered(reg, "https://app.example/cb"));
    REQUIRE_FALSE(redirect_uri_registered(reg, "https://app.example/cb2"));
    REQUIRE_FALSE(redirect_uri_registered(reg, "https://app.example/cb?x=1"));
    REQUIRE(redirect_uri_registered(reg, "http://127.0.0.1:5555/cb"));
    REQUIRE_FALSE(redirect_uri_registered(reg, "http://127.0.0.1:5555/other"));
    REQUIRE_FALSE(redirect_uri_registered(reg, "http://localhost:1000/cb"));  // other host

    REQUIRE_EQ(add_query("https://a/cb", {{"code", "a b"}, {"state", ""}}), std::string("https://a/cb?code=a%20b"));
    REQUIRE_EQ(add_query("https://a/cb?x=1", {{"code", "c"}}), std::string("https://a/cb?x=1&code=c"));
}

TEST_CASE("OAuth: dynamic client registration") {
    TestKey key;
    auto ok = register_client(json{{"redirect_uris", {kRedirect}}, {"client_name", "Claude"},
                                   {"grant_types", {"authorization_code", "refresh_token"}},
                                   {"token_endpoint_auth_method", "none"}}, kNow);
    REQUIRE(std::holds_alternative<json>(ok));
    const json& reg = std::get<json>(ok);
    REQUIRE_EQ(reg["client_name"].get<std::string>(), std::string("Claude"));
    REQUIRE_EQ(reg["token_endpoint_auth_method"].get<std::string>(), std::string("none"));
    auto client = find_client(reg["client_id"].get<std::string>(), kNow);
    REQUIRE(client.has_value());
    REQUIRE_EQ(client->redirect_uris.size(), std::size_t(1));

    auto error_of = [](const json& req) {
        auto r = register_client(req, kNow);
        return std::holds_alternative<OAuthError>(r) ? std::get<OAuthError>(r).error : std::string();
    };
    REQUIRE_EQ(error_of(json::array()), std::string("invalid_client_metadata"));
    REQUIRE_EQ(error_of(json::object()), std::string("invalid_redirect_uri"));
    REQUIRE_EQ(error_of(json{{"redirect_uris", {"http://evil.example/cb"}}}), std::string("invalid_redirect_uri"));
    REQUIRE_EQ(error_of(json{{"redirect_uris", {kRedirect}}, {"token_endpoint_auth_method", "client_secret_basic"}}),
               std::string("invalid_client_metadata"));
    REQUIRE_EQ(error_of(json{{"redirect_uris", {kRedirect}}, {"grant_types", {"client_credentials"}}}),
               std::string("invalid_client_metadata"));

    REQUIRE_FALSE(find_client("garbage", kNow).has_value());
}

TEST_CASE("OAuth: without MCP_OAUTH_TOKEN_KEY nothing is issued") {
    asio_full_mcp::testing::unset_env("MCP_OAUTH_TOKEN_KEY");
    auto r = register_client(json{{"redirect_uris", {kRedirect}}}, kNow);
    REQUIRE(std::holds_alternative<OAuthError>(r));
    REQUIRE_EQ(std::get<OAuthError>(r).error, std::string("server_error"));
}

TEST_CASE("OAuth: authorization request checks") {
    TestKey key;
    const std::string id = register_test_client();
    REQUIRE(check_authorize_request(authorize_request(id), kOrigin, kNow).fatal.empty());
    REQUIRE_FALSE(check_authorize_request(authorize_request(id), kOrigin, kNow).error.has_value());

    auto with = [&](auto change) { auto r = authorize_request(id); change(r); return check_authorize_request(r, kOrigin, kNow); };
    // Fatal: never redirect to an untrusted target.
    REQUIRE_FALSE(with([](AuthorizeRequest& r) { r.client_id = "x"; }).fatal.empty());
    REQUIRE_FALSE(with([](AuthorizeRequest& r) { r.redirect_uri = "https://evil.example/cb"; }).fatal.empty());
    REQUIRE_FALSE(with([](AuthorizeRequest& r) { r.redirect_uri = ""; }).fatal.empty());
    // Redirect back with an error.
    REQUIRE_EQ(with([](AuthorizeRequest& r) { r.response_type = "token"; }).error->error,
               std::string("unsupported_response_type"));
    REQUIRE_EQ(with([](AuthorizeRequest& r) { r.code_challenge = ""; }).error->error, std::string("invalid_request"));
    REQUIRE_EQ(with([](AuthorizeRequest& r) { r.code_challenge_method = "plain"; }).error->error,
               std::string("invalid_request"));
    REQUIRE_EQ(with([](AuthorizeRequest& r) { r.resource = "https://other.example/mcp"; }).error->error,
               std::string("invalid_target"));
    REQUIRE_FALSE(with([](AuthorizeRequest& r) { r.resource = ""; }).error.has_value());
}

TEST_CASE("OAuth: code grant issues tokens once, with PKCE") {
    TestKey key;
    const std::string id = register_test_client();
    const std::string code = code_for(id);
    const std::map<std::string, std::string> form = {
        {"grant_type", "authorization_code"}, {"code", code}, {"redirect_uri", kRedirect}, {"code_verifier", kVerifier}};

    // Wrong verifier, redirect URI or client: rejected (and the code stays usable).
    auto bad_verifier = form; bad_verifier["code_verifier"] = std::string(43, 'a');
    REQUIRE_EQ(token(bad_verifier, id).body["error"].get<std::string>(), std::string("invalid_grant"));
    auto bad_redirect = form; bad_redirect["redirect_uri"] = "https://app.example/other";
    REQUIRE_EQ(token(bad_redirect, id).body["error"].get<std::string>(), std::string("invalid_grant"));
    const std::string other_client = register_test_client();
    REQUIRE_EQ(token(form, other_client).body["error"].get<std::string>(), std::string("invalid_grant"));
    REQUIRE_EQ(token(form, "").status, http::status::unauthorized);
    REQUIRE_EQ(token(form, "garbage").body["error"].get<std::string>(), std::string("invalid_client"));

    auto ok = token(form, id);
    REQUIRE_EQ(ok.status, http::status::ok);
    REQUIRE_EQ(ok.body["token_type"].get<std::string>(), std::string("Bearer"));
    REQUIRE_EQ(ok.body["expires_in"].get<long long>(), kAccessTokenTtlSeconds);
    REQUIRE_EQ(ok.body["scope"].get<std::string>(), kScope);  // the provider's scope
    auto subject = subject_from_access_token(ok.body["access_token"].get<std::string>(), kNow);
    REQUIRE(subject.has_value());
    REQUIRE(*subject == kSubject);  // the provider's subject, unchanged

    // Replay of the same code: rejected.
    REQUIRE_EQ(token(form, id).body["error"].get<std::string>(), std::string("invalid_grant"));

    // A code works for 10 minutes (time to copy it by hand), not longer.
    REQUIRE_EQ(kCodeTtlSeconds, 600LL);
    auto in_time = form; in_time["code"] = code_for(id);
    REQUIRE_EQ(token(in_time, id, kNow + kCodeTtlSeconds - 1).status, http::status::ok);
    auto late = form; late["code"] = code_for(id);
    REQUIRE_EQ(token(late, id, kNow + kCodeTtlSeconds).body["error"].get<std::string>(), std::string("invalid_grant"));
}

TEST_CASE("OAuth: refresh grant and token expiry") {
    TestKey key;
    const std::string id = register_test_client();
    auto first = token({{"grant_type", "authorization_code"}, {"code", code_for(id)},
                        {"redirect_uri", kRedirect}, {"code_verifier", kVerifier}}, id);
    const std::string access = first.body["access_token"].get<std::string>();
    const std::string refresh = first.body["refresh_token"].get<std::string>();

    REQUIRE(subject_from_access_token(access, kNow + kAccessTokenTtlSeconds - 1).has_value());
    REQUIRE_FALSE(subject_from_access_token(access, kNow + kAccessTokenTtlSeconds).has_value());

    const long long later = kNow + 10 * 24 * 3600;
    auto renewed = token({{"grant_type", "refresh_token"}, {"refresh_token", refresh}}, id, later);
    REQUIRE_EQ(renewed.status, http::status::ok);
    REQUIRE(*subject_from_access_token(renewed.body["access_token"].get<std::string>(), later) == kSubject);

    REQUIRE_EQ(token({{"grant_type", "refresh_token"}, {"refresh_token", refresh}}, register_test_client(), later)
                   .body["error"].get<std::string>(), std::string("invalid_grant"));
    REQUIRE_EQ(token({{"grant_type", "refresh_token"}, {"refresh_token", refresh}}, id, kNow + kRefreshTokenTtlSeconds)
                   .body["error"].get<std::string>(), std::string("invalid_grant"));
    REQUIRE_EQ(token({{"grant_type", "password"}}, id).body["error"].get<std::string>(),
               std::string("unsupported_grant_type"));
}

TEST_CASE("OAuth: token kinds can't stand in for each other") {
    TestKey key;
    const std::string id = register_test_client();
    const std::string code = code_for(id);
    auto tokens = token({{"grant_type", "authorization_code"}, {"code", code},
                         {"redirect_uri", kRedirect}, {"code_verifier", kVerifier}}, id);
    const std::string refresh = tokens.body["refresh_token"].get<std::string>();
    const std::string access = tokens.body["access_token"].get<std::string>();

    // Only an access token is a bearer token for /mcp.
    REQUIRE_FALSE(subject_from_access_token(refresh, kNow).has_value());
    REQUIRE_FALSE(subject_from_access_token(code_for(id), kNow).has_value());
    REQUIRE_FALSE(subject_from_access_token(id, kNow).has_value());
    // An access token is not a refresh token or a code.
    REQUIRE_EQ(token({{"grant_type", "refresh_token"}, {"refresh_token", access}}, id).body["error"].get<std::string>(),
               std::string("invalid_grant"));
    // Another key: nothing opens.
    asio_full_mcp::testing::set_env("MCP_OAUTH_TOKEN_KEY", std::string(64, 'c').c_str());
    REQUIRE_FALSE(subject_from_access_token(access, kNow).has_value());
}

TEST_CASE("OAuth: authorization server metadata") {
    json doc = authorization_server_metadata(kOrigin, kScope);
    REQUIRE_EQ(doc["scopes_supported"][0].get<std::string>(), kScope);
    REQUIRE_FALSE(doc.contains("service_documentation"));
    REQUIRE_EQ(authorization_server_metadata(kOrigin, kScope, "/docs")["service_documentation"].get<std::string>(),
               kOrigin + "/docs");
    REQUIRE_EQ(doc["issuer"].get<std::string>(), kOrigin);
    REQUIRE_EQ(doc["authorization_endpoint"].get<std::string>(), kOrigin + "/authorize");
    REQUIRE_EQ(doc["token_endpoint"].get<std::string>(), kOrigin + "/token");
    REQUIRE_EQ(doc["registration_endpoint"].get<std::string>(), kOrigin + "/register");
    REQUIRE_EQ(doc["code_challenge_methods_supported"][0].get<std::string>(), std::string("S256"));
    bool offline = false;
    for (const auto& s : doc["scopes_supported"]) offline |= s == "offline_access";
    REQUIRE(offline);  // Claude then asks for a refresh token
}

TEST_CASE("OAuth: a token without an object subject is not an access token") {
    TestKey key;
    auto no_subject = seal_claims({{"typ", "at"}, {"exp", kNow + 60}});
    auto string_subject = seal_claims({{"typ", "at"}, {"s", "x"}, {"exp", kNow + 60}});
    REQUIRE_FALSE(subject_from_access_token(*no_subject, kNow).has_value());
    REQUIRE_FALSE(subject_from_access_token(*string_subject, kNow).has_value());
    // A grant without a subject issues nothing.
    REQUIRE_EQ(issue_tokens(json(), "h", kScope, kNow).body["error"].get<std::string>(), std::string("invalid_grant"));
}

// Owner rule: real accounts never have to sign in again. An access token
// sealed by the code before seal()/open() were split into seal_with()/
// open_with() (test key 'd'*64, expires 2100, placeholder subject) still opens.
TEST_CASE("OAuth: an access token sealed before the crypto refactor still validates") {
    asio_full_mcp::testing::set_env("MCP_OAUTH_TOKEN_KEY", std::string(64, 'd').c_str());
    const std::string old_token =
        "h0gcAjY8oUSqtLUrJioI4PRYsEbSCxXD8Gqpz1oQrBNTcLoudTmxfBVJ8QFhkaYVUhwhOck25O45WmWTEZkr7ydMn2redfr4HFOFT5o_"
        "GnGmDH4JRNvA0llccbhmBI3R0bFpDRjiaVIH5EwOXWqdbYM41mc";
    auto subject = subject_from_access_token(old_token, kNow);
    REQUIRE(subject.has_value());
    json s = *subject;
    REQUIRE_EQ(s["u"].get<std::string>(), std::string("user@example.invalid"));
    asio_full_mcp::testing::unset_env("MCP_OAUTH_TOKEN_KEY");
}

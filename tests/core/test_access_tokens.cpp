// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/access_tokens.hpp"
#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "asio_full_mcp/testing/test_framework.hpp"

#include <functional>
#include <stdexcept>

// The public test-token helpers (asio_full_mcp/testing/access_tokens.hpp):
// tokens they make pass the server's /mcp protection like tokens from
// POST /token, and they read real tokens back. Public API only, as in an
// application's plugin tests.

using namespace asio_full_mcp::testing::oauth;
using asio_full_mcp::testing::access_token_subject;
using asio_full_mcp::testing::make_access_token;

namespace {

std::shared_ptr<McpServerState> fake_server() {
    return make_state([](McpServerState& state) { mcp_oauth::enable_oauth_server(state, fake_provider()); });
}

bool throws_invalid_argument(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

}  // namespace

TEST_CASE("Test tokens: make_access_token() opens /mcp and carries the subject") {
    TestKey key;
    LoopbackServer server(fake_server());
    const std::string token = make_access_token({{"user", "alice"}, {"tier", 2}});

    REQUIRE_EQ(server.post_mcp(kInitialize, token).result(), http::status::ok);
    REQUIRE_EQ(server.post_mcp(kInitialize, "").result(), http::status::unauthorized);

    auto subject = access_token_subject(token);
    REQUIRE(subject.has_value());
    json s = *subject;
    REQUIRE_EQ(s["user"].get<std::string>(), std::string("alice"));
    REQUIRE_EQ(s["tier"].get<int>(), 2);
    // The core's own check agrees.
    REQUIRE(mcp_oauth::subject_from_access_token(token, mcp_oauth::now_seconds()).has_value());
}

TEST_CASE("Test tokens: expired tokens and tokens under another key are refused") {
    TestKey key;
    LoopbackServer server(fake_server());
    const std::string expired = make_access_token({{"user", "alice"}}, {.valid_for = std::chrono::seconds(-1)});
    REQUIRE_FALSE(access_token_subject(expired).has_value());
    REQUIRE_EQ(server.post_mcp(kInitialize, expired).result(), http::status::unauthorized);

    const std::string other_key(64, 'e');
    const std::string foreign = make_access_token({{"user", "alice"}}, {.key_hex = other_key});
    REQUIRE_FALSE(access_token_subject(foreign).has_value());
    REQUIRE_EQ(server.post_mcp(kInitialize, foreign).result(), http::status::unauthorized);
    REQUIRE(access_token_subject(foreign, other_key).has_value());
    // An explicit key equal to the server's gives a token the server accepts.
    const std::string explicit_key = make_access_token({{"user", "bob"}}, {.key_hex = key.hex()});
    REQUIRE_EQ(server.post_mcp(kInitialize, explicit_key).result(), http::status::ok);
}

TEST_CASE("Test tokens: a token from the real sign-in reads back, a refresh token does not") {
    TestKey key;
    LoopbackServer server(fake_server());
    const std::string client_id = server.register_client();
    auto fields = authorize_fields(client_id);
    fields.push_back({"user", "carol"});
    fields.push_back({"pin", "1234"});
    const std::string code = code_from(server.post_form("/authorize", fields));
    REQUIRE_FALSE(code.empty());
    auto tokens = server.post_form("/token", {{"grant_type", "authorization_code"}, {"code", code},
        {"redirect_uri", kRedirect}, {"client_id", client_id}, {"code_verifier", kVerifier}});
    REQUIRE_EQ(tokens.result(), http::status::ok);
    json t = json::parse(tokens.body());

    auto subject = access_token_subject(t["access_token"].get<std::string>());
    REQUIRE(subject.has_value());
    json s = *subject;
    REQUIRE_EQ(s["user"].get<std::string>(), std::string("carol"));
    REQUIRE_FALSE(access_token_subject(t["refresh_token"].get<std::string>()).has_value());
    REQUIRE_FALSE(access_token_subject("not-a-token").has_value());
}

// Owner rule: real accounts never have to sign in again. The pre-change
// fixture of test_oauth_protocol.cpp (test key 'd'*64, expires 2100,
// placeholder subject) reads back through the public helper too.
TEST_CASE("Test tokens: a token sealed by an earlier release reads back") {
    const std::string old_token =
        "h0gcAjY8oUSqtLUrJioI4PRYsEbSCxXD8Gqpz1oQrBNTcLoudTmxfBVJ8QFhkaYVUhwhOck25O45WmWTEZkr7ydMn2redfr4HFOFT5o_"
        "GnGmDH4JRNvA0llccbhmBI3R0bFpDRjiaVIH5EwOXWqdbYM41mc";
    auto subject = access_token_subject(old_token, std::string(64, 'd'));
    REQUIRE(subject.has_value());
    json s = *subject;
    REQUIRE_EQ(s["u"].get<std::string>(), std::string("user@example.invalid"));
}

TEST_CASE("Test tokens: a non-object subject or a missing or malformed key throws") {
    {
        TestKey key;
        REQUIRE(throws_invalid_argument([] { make_access_token(json("alice")); }));
        REQUIRE(throws_invalid_argument([] { make_access_token({{"user", "a"}}, {.key_hex = "abc"}); }));
        REQUIRE(throws_invalid_argument([] { access_token_subject("x", std::string(64, 'g')); }));
    }
    // No MCP_OAUTH_TOKEN_KEY (TestKey removed it again).
    REQUIRE(throws_invalid_argument([] { make_access_token({{"user", "a"}}); }));
    REQUIRE(throws_invalid_argument([] { access_token_subject("x"); }));
}

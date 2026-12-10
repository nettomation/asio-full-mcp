// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_env.hpp"
#include "asio_full_mcp/http_listener.hpp"
#include "asio_full_mcp/oauth_provider.hpp"
#include "asio_full_mcp/server_state.hpp"

#include <cctype>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// ============================================================================
// OAuth and HTTP test helpers (target asio_full_mcp::testing)
//
// A test-only token key, a server on a loopback port with an HTTP client for
// it (LoopbackServer), a fake OAuthProvider (no network) and the steps of an
// authorization-code sign-in. Public API only.
// ============================================================================

namespace asio_full_mcp::testing::oauth {

namespace detail {

// application/x-www-form-urlencoded value (RFC 3986 unreserved kept).
inline std::string url_encode(std::string_view v) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : v) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

inline int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace detail

// `uri` with the non-empty `params` appended as a query string.
inline std::string add_query(const std::string& uri, const std::vector<std::pair<std::string, std::string>>& params) {
    std::string out = uri;
    char sep = uri.find('?') == std::string::npos ? '?' : '&';
    for (const auto& [k, v] : params) {
        if (v.empty()) continue;
        out += sep + k + "=" + detail::url_encode(v);
        sep = '&';
    }
    return out;
}

// Decoded value of `key` in a query string or form body ("" if absent).
inline std::string form_field(std::string_view body, std::string_view key) {
    const std::string needle = std::string(key) + "=";
    size_t pos = 0;
    while (pos <= body.size()) {
        const size_t amp = body.find('&', pos);
        const std::string_view pair = body.substr(pos, amp == std::string_view::npos ? std::string_view::npos : amp - pos);
        if (pair.substr(0, needle.size()) == needle) {
            const std::string_view encoded = pair.substr(needle.size());
            std::string decoded;
            for (size_t i = 0; i < encoded.size(); ++i) {
                const int hi = encoded[i] == '%' && i + 2 < encoded.size() ? detail::hex_digit(encoded[i + 1]) : -1;
                const int lo = hi >= 0 ? detail::hex_digit(encoded[i + 2]) : -1;
                if (encoded[i] == '+') {
                    decoded += ' ';
                } else if (hi >= 0 && lo >= 0) {
                    decoded += static_cast<char>((hi << 4) | lo);
                    i += 2;
                } else {
                    decoded += encoded[i];
                }
            }
            return decoded;
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return "";
}

// All sign-in POSTs of the test run come from 127.0.0.1; the default limit
// (5 per 15 minutes) would make later tests fail. Set before main(), so
// before sign_in_limiter() reads it; an explicit setting wins.
inline const bool kRelaxedSignInLimit = (set_env("MCP_OAUTH_LOGIN_MAX_ATTEMPTS", "1000", false), true);
// Same for new MCP sessions (default 30 per minute per client): the
// integration tests open more than that from 127.0.0.1 within a minute.
inline const bool kRelaxedSessionLimit = (set_env("MCP_INIT_MAX_PER_MINUTE", "1000", false), true);

// Sets a test-only MCP_OAUTH_TOKEN_KEY for the lifetime of the object.
// hex() is the key itself, e.g. for make_access_token() (access_tokens.hpp)
// with an explicit key.
struct TestKey {
    explicit TestKey(char c = 'd') : hex_(64, c) { set_env("MCP_OAUTH_TOKEN_KEY", hex_.c_str()); }
    ~TestKey() { unset_env("MCP_OAUTH_TOKEN_KEY"); }
    TestKey(const TestKey&) = delete;
    TestKey& operator=(const TestKey&) = delete;
    const std::string& hex() const { return hex_; }

private:
    std::string hex_;
};

inline const std::string kRedirect = "http://127.0.0.1:9999/callback";
// RFC 7636 appendix B example
inline const std::string kVerifier = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
inline const std::string kChallenge = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
inline const json kInitialize = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                                 {"params", {{"protocolVersion", "2025-03-26"}}}};

// Fake sign-in: fields "user" and "pin". pin "wrong" is rejected, "down"
// unavailable, "custom" rejected with its own message, "nobj" returns
// an invalid subject; anything else signs in as {"user": <user>, "tier": 2}.
inline mcp_oauth::OAuthProvider fake_provider() {
    mcp_oauth::OAuthProvider p;
    p.scope = "fake-scope";
    p.display_name = "Fake Service";
    p.fields = {{"user", "User name", "text", "username", 20, ""},
                {"pin", "PIN", "password", "off", 8, "Four digits."}};
    p.verify = [](const mcp_oauth::SignInForm& form) -> net::awaitable<mcp_oauth::SignInResult> {
        using mcp_oauth::SignInOutcome;
        const std::string& pin = form.at("pin");
        if (pin == "wrong") co_return mcp_oauth::SignInResult{SignInOutcome::rejected, json::object(), ""};
        if (pin == "down") co_return mcp_oauth::SignInResult{SignInOutcome::unavailable, json::object(), ""};
        if (pin == "custom") co_return mcp_oauth::SignInResult{SignInOutcome::rejected, json::object(), "Locked <x>."};
        if (pin == "nobj") co_return mcp_oauth::SignInResult{SignInOutcome::ok, "x", ""};
        co_return mcp_oauth::SignInResult{SignInOutcome::ok, {{"user", form.at("user")}, {"tier", 2}}, ""};
    };
    p.texts.heading = "Fake Service";
    p.texts.connect_target = "your fake account";
    p.texts.rejected = "Fake rejected.";
    p.texts.unavailable = "Fake unavailable.";
    return p;
}

// A server state with only `setup` applied (no linked plugins).
template <typename Setup>
std::shared_ptr<McpServerState> make_state(Setup setup) {
    auto state = std::make_shared<McpServerState>();
    state->wire_list_changed_notifications();
    setup(*state);
    return state;
}

// Runs `state` on 127.0.0.1:<random port> until destroyed.
struct LoopbackServer {
    std::shared_ptr<McpServerState> state;
    net::io_context ioc{1};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::thread thread;

    explicit LoopbackServer(std::shared_ptr<McpServerState> s) : state(std::move(s)) {
        net::co_spawn(ioc, listen_loop(acceptor, *state, nullptr), net::detached);
        thread = std::thread([this] { ioc.run(); });
    }
    ~LoopbackServer() {
        state->shutdown.initiate_shutdown();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }

    http::response<http::string_body> request(http::verb verb, const std::string& target,
                                              const std::string& body = "",
                                              const std::string& content_type = "",
                                              const std::map<std::string, std::string>& headers = {}) {
        net::io_context cioc;
        beast::tcp_stream stream(cioc);
        stream.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), acceptor.local_endpoint().port()});
        http::request<http::string_body> req{verb, target, 11};
        req.set(http::field::host, "127.0.0.1");
        req.keep_alive(false);
        for (const auto& [k, v] : headers) req.set(k, v);
        if (!body.empty()) {
            req.set(http::field::content_type, content_type);
            req.body() = body;
            req.prepare_payload();
        }
        http::write(stream, req);
        beast::flat_buffer buffer;
        http::response<http::string_body> res;
        http::read(stream, buffer, res);
        return res;
    }

    static std::string form(const std::vector<std::pair<std::string, std::string>>& fields) {
        return add_query("", fields).substr(1);  // "?a=1&b=2" -> "a=1&b=2"
    }

    http::response<http::string_body> post_form(const std::string& target,
                                                const std::vector<std::pair<std::string, std::string>>& fields) {
        return request(http::verb::post, target, form(fields), "application/x-www-form-urlencoded");
    }

    http::response<http::string_body> post_mcp(const json& body, const std::string& access_token,
                                               const std::string& session = "") {
        std::map<std::string, std::string> headers = {{"Accept", "application/json, text/event-stream"}};
        if (!access_token.empty()) headers["Authorization"] = "Bearer " + access_token;
        if (!session.empty()) headers["Mcp-Session-Id"] = session;
        return request(http::verb::post, "/mcp", body.dump(), "application/json", headers);
    }

    // POST /register with `redirect` and returns the client_id.
    std::string register_client(const std::string& redirect = kRedirect, const std::string& name = "Test App") {
        auto reg = request(http::verb::post, "/register",
                           json{{"redirect_uris", {redirect}}, {"client_name", name}}.dump(), "application/json");
        REQUIRE_EQ(reg.result(), http::status::created);
        return json::parse(reg.body())["client_id"].get<std::string>();
    }
};

inline std::string header(const http::response<http::string_body>& res, std::string_view name) {
    auto it = res.find(name);
    return it == res.end() ? "" : std::string(it->value());
}

inline std::vector<std::pair<std::string, std::string>> authorize_fields(const std::string& client_id,
                                                                         const std::string& challenge = kChallenge) {
    return {{"response_type", "code"}, {"client_id", client_id}, {"redirect_uri", kRedirect},
            {"state", "s1"}, {"code_challenge", challenge}, {"code_challenge_method", "S256"},
            {"resource", "http://127.0.0.1/mcp"}};
}

inline std::string authorize_url(const std::vector<std::pair<std::string, std::string>>& fields) {
    return add_query("/authorize", fields);
}

// The code from a sign-in redirect's Location header ("" if none).
inline std::string code_from(const http::response<http::string_body>& res) {
    const std::string location = header(res, "Location");
    const auto q = location.find('?');
    return q == std::string::npos ? "" : form_field(location.substr(q + 1), "code");
}

} // namespace asio_full_mcp::testing::oauth

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "host_validation.hpp"
#include "asio_full_mcp/mcp_auth.hpp"

// DNS-rebinding protection (host_validation.hpp): parsing and matching of
// Host / Origin values, the configuration from ServerOptions and the
// environment, and the HTTP transport refusing foreign hosts before
// anything else runs.

namespace {

using namespace host_validation;
using asio_full_mcp::testing::oauth::LoopbackServer;
using Headers = std::map<std::string, std::string>;

http::request<http::string_body> request_with(const Headers& headers) {
    http::request<http::string_body> req{http::verb::post, "/mcp", 11};
    for (const auto& [k, v] : headers) req.insert(k, v);
    return req;
}

Verdict verdict(const HostValidation& config, const Headers& headers, bool trusted = false) {
    return check_host_and_origin(config, request_with(headers), trusted).verdict;
}

const std::string kInitialize =
    R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})";

// POST /mcp initialize with extra headers (they may replace Host).
http::response<http::string_body> post_initialize(LoopbackServer& server, const Headers& headers) {
    Headers all = {{"Accept", "application/json, text/event-stream"}};
    all.insert(headers.begin(), headers.end());
    return server.request(http::verb::post, "/mcp", kInitialize, "application/json", all);
}

// A raw request (for one without a Host header); returns the status line.
std::string raw_status(unsigned short port, const std::string& request) {
    net::io_context ioc;
    tcp::socket socket(ioc);
    socket.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), port});
    net::write(socket, net::buffer(request));
    std::string response;
    boost::system::error_code ec;
    net::read_until(socket, net::dynamic_buffer(response), "\r\n", ec);
    return response.substr(0, response.find("\r\n"));
}

const Headers kUpgrade = {{"Connection", "Upgrade"},
                          {"Upgrade", "websocket"},
                          {"Sec-WebSocket-Version", "13"},
                          {"Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ=="}};

Headers with(Headers base, const Headers& extra) {
    for (const auto& [k, v] : extra) base[k] = v;
    return base;
}

} // namespace

// ---------------------------------------------------------------------------
// Parsing and matching
// ---------------------------------------------------------------------------

TEST_CASE("HostValidation: host_of_authority strips the port, IPv6 brackets and case") {
    using Opt = std::optional<std::string>;
    REQUIRE(host_of_authority("localhost") == Opt("localhost"));
    REQUIRE(host_of_authority("LocalHost:8080") == Opt("localhost"));
    REQUIRE(host_of_authority("127.0.0.1:18443") == Opt("127.0.0.1"));
    REQUIRE(host_of_authority("[::1]:8080") == Opt("::1"));
    REQUIRE(host_of_authority("[::1]") == Opt("::1"));
    REQUIRE(host_of_authority("::1") == Opt("::1"));  // bare IPv6 (no port possible)
    REQUIRE(host_of_authority("[2001:DB8::1]:443") == Opt("2001:db8::1"));
    REQUIRE(host_of_authority("MCP.Example.COM") == Opt("mcp.example.com"));
}

TEST_CASE("HostValidation: host_of_authority rejects empty and garbage values") {
    for (const char* bad : {"", ":8080", "localhost:", "localhost:abc", "localhost:123456", "evil.example/",
                            "user@localhost", "local host", "[::1", "[::1]x", "[::1]:", "[localhost]", "a\"b",
                            "evil.example:80:80", "::g"}) {
        if (host_of_authority(bad)) std::cerr << "accepted: '" << bad << "'\n";
        REQUIRE(!host_of_authority(bad));
    }
}

TEST_CASE("HostValidation: host_of_origin takes the host of <scheme>://<authority>") {
    using Opt = std::optional<std::string>;
    REQUIRE(host_of_origin("http://localhost:3000") == Opt("localhost"));
    REQUIRE(host_of_origin("HTTPS://Example.COM") == Opt("example.com"));
    REQUIRE(host_of_origin("http://[::1]:5173") == Opt("::1"));
    REQUIRE(host_of_origin("chrome-extension://abcdef") == Opt("abcdef"));
    for (const char* bad : {"null", "", "localhost", "://localhost", "http://", "http://localhost/path",
                            "http://user@localhost", "ht tp://localhost", "http:/localhost"}) {
        REQUIRE(!host_of_origin(bad));
    }
}

TEST_CASE("HostValidation: loopback names are always allowed, others only when configured") {
    HostValidation config;
    for (const char* h : {"localhost", "127.0.0.1", "::1"}) REQUIRE(host_allowed(config, h));
    REQUIRE(!host_allowed(config, "mcp.example.com"));
    REQUIRE(!host_allowed(config, "127.0.0.2"));
    REQUIRE(!host_allowed(config, "localhost."));
    config.allowed_hosts = {"mcp.example.com"};
    REQUIRE(host_allowed(config, "mcp.example.com"));
    REQUIRE(!host_allowed(config, "sub.mcp.example.com"));
}

TEST_CASE("HostValidation: Host is required and must be allowed") {
    const HostValidation config;
    REQUIRE(verdict(config, {{"Host", "127.0.0.1:8080"}}) == Verdict::allowed);
    REQUIRE(verdict(config, {{"Host", "LOCALHOST"}}) == Verdict::allowed);
    REQUIRE(verdict(config, {{"Host", "[::1]:8080"}}) == Verdict::allowed);
    REQUIRE(verdict(config, {}) == Verdict::missing_host);
    REQUIRE(verdict(config, {{"Host", ""}}) == Verdict::missing_host);
    REQUIRE(verdict(config, {{"Host", "evil.example"}}) == Verdict::host_not_allowed);
    REQUIRE(verdict(config, {{"Host", "evil.example/\"><script>"}}) == Verdict::host_not_allowed);

    auto two_hosts = request_with({{"Host", "localhost"}});
    two_hosts.insert(http::field::host, "evil.example");
    REQUIRE(check_host_and_origin(config, two_hosts, false).verdict == Verdict::missing_host);

    const auto result = check_host_and_origin(config, request_with({{"Host", "evil.example:80"}}), false);
    REQUIRE_EQ(result.header, std::string("Host"));
    REQUIRE_EQ(result.value, std::string("evil.example:80"));
}

TEST_CASE("HostValidation: Origin is optional, but when sent must name an allowed host") {
    const HostValidation config;
    const Headers host = {{"Host", "127.0.0.1"}};
    REQUIRE(verdict(config, host) == Verdict::allowed);
    REQUIRE(verdict(config, with(host, {{"Origin", "http://localhost:5173"}})) == Verdict::allowed);
    REQUIRE(verdict(config, with(host, {{"Origin", "http://evil.example"}})) == Verdict::origin_not_allowed);
    REQUIRE(verdict(config, with(host, {{"Origin", "null"}})) == Verdict::origin_not_allowed);
    REQUIRE(verdict(config, with(host, {{"Origin", "not a url"}})) == Verdict::origin_not_allowed);
    REQUIRE(verdict(config, with(host, {{"Origin", ""}})) == Verdict::origin_not_allowed);

    // Several Origin headers: every one must pass.
    auto two = request_with({{"Host", "127.0.0.1"}, {"Origin", "http://localhost"}});
    two.insert(http::field::content_type, "application/json");
    two.insert(http::field::origin, "http://evil.example");
    const auto result = check_host_and_origin(config, two, false);
    REQUIRE(result.verdict == Verdict::origin_not_allowed);
    REQUIRE_EQ(result.value, std::string("http://evil.example"));
}

TEST_CASE("HostValidation: X-Forwarded-Host counts only from a trusted proxy") {
    HostValidation config;
    const Headers forwarded = {{"Host", "127.0.0.1:8443"}, {"X-Forwarded-Host", "public.example"}};
    REQUIRE(verdict(config, forwarded, false) == Verdict::allowed);  // ignored, like client_host()
    REQUIRE(verdict(config, forwarded, true) == Verdict::host_not_allowed);
    config.allowed_hosts = {"public.example"};
    REQUIRE(verdict(config, forwarded, true) == Verdict::allowed);
    REQUIRE(verdict(config, with(forwarded, {{"X-Forwarded-Host", "public.example, evil.example"}}), true) ==
            Verdict::host_not_allowed);
    // The proxy's own Host still has to be allowed.
    REQUIRE(verdict(config, with(forwarded, {{"Host", "evil.example"}}), true) == Verdict::host_not_allowed);
}

TEST_CASE("HostValidation: switched off, nothing is checked") {
    HostValidation config;
    config.enabled = false;
    REQUIRE(verdict(config, {}) == Verdict::allowed);
    REQUIRE(verdict(config, {{"Host", "evil.example"}, {"Origin", "null"}}) == Verdict::allowed);
}

// ---------------------------------------------------------------------------
// Configuration: ServerOptions + environment
// ---------------------------------------------------------------------------

TEST_CASE("HostValidation: parse_switch accepts 0/false/off and 1/true/on") {
    for (const char* off : {"0", "false", "OFF", " off "}) REQUIRE(parse_switch(off) == std::optional<bool>(false));
    for (const char* on : {"1", "TRUE", "on"}) REQUIRE(parse_switch(on) == std::optional<bool>(true));
    for (const char* bad : {"", "no", "2", "disabled"}) REQUIRE(!parse_switch(bad));
}

TEST_CASE("HostValidation: on/off precedence is ServerOptions, then MCP_DNS_REBINDING_PROTECTION, then on") {
    const std::vector<std::string> none;
    auto r = resolve_host_validation(std::nullopt, none, nullptr, nullptr);
    REQUIRE(r.config.enabled);
    REQUIRE_EQ(r.enabled_by, std::string("default"));
    REQUIRE(r.warnings.empty());

    r = resolve_host_validation(std::nullopt, none, "false", nullptr);
    REQUIRE(!r.config.enabled);
    REQUIRE_EQ(r.enabled_by, std::string("MCP_DNS_REBINDING_PROTECTION"));
    REQUIRE(resolve_host_validation(std::nullopt, none, "1", nullptr).config.enabled);
    REQUIRE(resolve_host_validation(std::nullopt, none, "", nullptr).config.enabled);  // empty = unset

    r = resolve_host_validation(std::nullopt, none, "maybe", nullptr);  // invalid: stays on, warns
    REQUIRE(r.config.enabled);
    REQUIRE_EQ(r.warnings.size(), 1u);

    r = resolve_host_validation(true, none, "0", nullptr);  // code wins over the environment
    REQUIRE(r.config.enabled);
    REQUIRE_EQ(r.enabled_by, std::string("ServerOptions"));
    r = resolve_host_validation(false, none, "1", nullptr);
    REQUIRE(!r.config.enabled);
}

TEST_CASE("HostValidation: allowed hosts are MCP_ALLOWED_HOSTS plus ServerOptions, normalized") {
    const auto r = resolve_host_validation(std::nullopt, {"code.example", "A.example", "localhost", "bad/host"},
                                           nullptr, " A.example, b.example:8443 ,,[2001:DB8::1],127.0.0.1");
    REQUIRE(r.config.allowed_hosts ==
            std::vector<std::string>({"a.example", "b.example", "2001:db8::1", "code.example"}));
    REQUIRE_EQ(r.warnings.size(), 1u);  // bad/host
    REQUIRE(r.warnings[0].find("bad/host") != std::string::npos);
    REQUIRE_EQ(describe(r), std::string("DNS-rebinding protection: on (allowed hosts: localhost, 127.0.0.1, ::1, "
                                        "a.example, b.example, 2001:db8::1, code.example)"));
    const auto off = resolve_host_validation(std::nullopt, {}, "off", nullptr);
    REQUIRE_EQ(describe(off), std::string("DNS-rebinding protection: off (set by MCP_DNS_REBINDING_PROTECTION); "
                                          "Host and Origin are not checked"));
}

TEST_CASE("HostValidation: rejected values are logged once each, bounded, and sanitized") {
    REQUIRE_EQ(printable("ok.example"), std::string("ok.example"));
    REQUIRE_EQ(printable("a\r\nb\x7f\xc3"), std::string("a??b??"));
    REQUIRE_EQ(printable(std::string(200, 'x')), std::string(80, 'x') + "...");

    const Result first{Verdict::host_not_allowed, "Host", "log-once.example"};
    const bool logged = log_rejection_once(first, "127.0.0.1");
    REQUIRE(!log_rejection_once(first, "127.0.0.1"));  // the same value again: silent
    int lines = logged ? 1 : 0;
    for (int i = 0; i < 2 * static_cast<int>(kMaxLoggedRejections); ++i) {
        if (log_rejection_once({Verdict::origin_not_allowed, "Origin", "http://flood" + std::to_string(i)}, "x")) {
            ++lines;
        }
    }
    REQUIRE(lines <= static_cast<int>(kMaxLoggedRejections));
    REQUIRE(!log_rejection_once({Verdict::host_not_allowed, "Host", "after-the-limit.example"}, "x"));
}

// ---------------------------------------------------------------------------
// HTTP transport
// ---------------------------------------------------------------------------

TEST_CASE("HostValidation/HTTP: loopback Host and Origin are served, a foreign Host gets 403") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    REQUIRE(post_initialize(server, {}).result() == http::status::ok);  // Host: 127.0.0.1, no Origin
    REQUIRE(post_initialize(server, {{"Host", "localhost:1234"}}).result() == http::status::ok);
    REQUIRE(post_initialize(server, {{"Host", "[::1]:80"}, {"Origin", "http://localhost:5173"}}).result() ==
            http::status::ok);

    const auto res = post_initialize(server, {{"Host", "evil.example"}});
    REQUIRE(res.result() == http::status::forbidden);
    REQUIRE(!res.keep_alive());
    json body = json::parse(res.body());  // JSON-RPC error like other HTTP-level errors of /mcp
    REQUIRE_EQ(body["error"]["message"].get<std::string>(), std::string("Host not allowed"));
    REQUIRE(res.find("Mcp-Session-Id") == res.end());
    REQUIRE_EQ(server.state->sessions.active_session_count(), 3u);  // only the three accepted ones

    // Pages too, with a plain-text body.
    const auto page = server.request(http::verb::get, "/no-such-page", "", "", {{"Host", "evil.example"}});
    REQUIRE(page.result() == http::status::forbidden);
    REQUIRE_EQ(page.body(), std::string("Host not allowed"));
    REQUIRE(server.request(http::verb::get, "/no-such-page").result() == http::status::not_found);
}

TEST_CASE("HostValidation/HTTP: a missing Host header gets 400") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    const auto port = server.acceptor.local_endpoint().port();
    REQUIRE_EQ(raw_status(port, "GET /no-such-page HTTP/1.1\r\nConnection: close\r\n\r\n"),
               std::string("HTTP/1.1 400 Bad Request"));
    REQUIRE_EQ(raw_status(port, "GET /no-such-page HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
               std::string("HTTP/1.1 404 Not Found"));
}

TEST_CASE("HostValidation/HTTP: a foreign or null Origin gets 403") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    for (const char* origin : {"http://evil.example", "null", "http://localhost/x"}) {
        const auto res = post_initialize(server, {{"Origin", origin}});
        REQUIRE(res.result() == http::status::forbidden);
        json body = json::parse(res.body());
        REQUIRE_EQ(body["error"]["message"].get<std::string>(), std::string("Origin not allowed"));
    }
    REQUIRE_EQ(server.state->sessions.active_session_count(), 0u);
}

TEST_CASE("HostValidation/HTTP: WebSocket upgrades are checked too") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    const auto foreign = server.request(http::verb::get, "/mcp", "", "", with(kUpgrade, {{"Origin", "http://evil.example"}}));
    REQUIRE(foreign.result() == http::status::forbidden);
    const auto foreign_host = server.request(http::verb::get, "/mcp", "", "", with(kUpgrade, {{"Host", "evil.example"}}));
    REQUIRE(foreign_host.result() == http::status::forbidden);
    REQUIRE_EQ(server.state->sessions.active_session_count(), 0u);

    const auto local = server.request(http::verb::get, "/mcp", "", "", with(kUpgrade, {{"Origin", "http://localhost:3000"}}));
    REQUIRE(local.result() == http::status::switching_protocols);
}

TEST_CASE("HostValidation/HTTP: checked before OAuth, so foreign hosts never see the 401 or metadata") {
    auto state = std::make_shared<McpServerState>();
    state->wire_list_changed_notifications();
    enable_mcp_auth(*state, McpAuthConfig{[](std::string_view) { return false; }, "", {}, ""});
    LoopbackServer server(state);
    REQUIRE(post_initialize(server, {}).result() == http::status::unauthorized);
    REQUIRE(post_initialize(server, {{"Host", "evil.example"}}).result() == http::status::forbidden);
    REQUIRE(server.request(http::verb::get, "/.well-known/oauth-protected-resource").result() == http::status::ok);
    REQUIRE(server.request(http::verb::get, "/.well-known/oauth-protected-resource", "", "",
                           {{"Host", "evil.example"}}).result() == http::status::forbidden);
}

TEST_CASE("HostValidation/HTTP: configured hosts are served; switched off, everything is as before") {
    auto state = asio_full_mcp::testing::make_server();
    state->host_validation.allowed_hosts = {"mcp.example.test"};
    LoopbackServer server(state);
    REQUIRE(post_initialize(server, {{"Host", "MCP.example.test:8443"}, {"Origin", "https://mcp.example.test"}})
                .result() == http::status::ok);
    REQUIRE(post_initialize(server, {{"Host", "other.example.test"}}).result() == http::status::forbidden);

    auto open = asio_full_mcp::testing::make_server();
    open->host_validation.enabled = false;
    LoopbackServer off(open);
    REQUIRE(post_initialize(off, {{"Host", "evil.example"}, {"Origin", "null"}}).result() == http::status::ok);
    const auto port = off.acceptor.local_endpoint().port();
    REQUIRE_EQ(raw_status(port, "GET /no-such-page HTTP/1.1\r\nConnection: close\r\n\r\n"),
               std::string("HTTP/1.1 404 Not Found"));
}

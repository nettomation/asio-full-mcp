// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "rate_limiter.hpp"
#include "trusted_proxy.hpp"

// RateLimiter (rate_limiter.hpp) and client identification behind a trusted
// proxy (trusted_proxy.hpp). Both are used for MCP session admission and by
// the OAuth sign-in page.

using Clock = RateLimiter::Clock;
using namespace std::chrono_literals;

TEST_CASE("RateLimiter: allows up to the per-client limit, then blocks") {
    RateLimiter rl(3, 60s, 100);
    auto t0 = Clock::now();
    REQUIRE(rl.check_and_record("1.1.1.1", t0).allowed);
    REQUIRE(rl.check_and_record("1.1.1.1", t0 + 1s).allowed);
    REQUIRE(rl.check_and_record("1.1.1.1", t0 + 2s).allowed);
    auto d = rl.check_and_record("1.1.1.1", t0 + 3s);
    REQUIRE(!d.allowed);
    REQUIRE_EQ(d.retry_after.count(), 57);  // oldest attempt (t0) leaves the window at t0+60s
}

TEST_CASE("RateLimiter: tracks clients independently") {
    RateLimiter rl(1, 60s, 100);
    auto t0 = Clock::now();
    REQUIRE(rl.check_and_record("a", t0).allowed);
    REQUIRE(!rl.check_and_record("a", t0).allowed);
    REQUIRE(rl.check_and_record("b", t0).allowed);
}

TEST_CASE("RateLimiter: window slides and blocked attempts are not counted") {
    RateLimiter rl(2, 60s, 100);
    auto t0 = Clock::now();
    REQUIRE(rl.check_and_record("a", t0).allowed);
    REQUIRE(rl.check_and_record("a", t0 + 10s).allowed);
    for (int i = 0; i < 20; ++i) REQUIRE(!rl.check_and_record("a", t0 + 20s).allowed);
    REQUIRE(rl.check_and_record("a", t0 + 61s).allowed);   // t0 expired, blocked ones not recorded
    REQUIRE(!rl.check_and_record("a", t0 + 62s).allowed);  // t0+10s and t0+61s still in window
}

TEST_CASE("RateLimiter: enforces the global cap across clients") {
    RateLimiter rl(10, 60s, 3);
    auto t0 = Clock::now();
    REQUIRE(rl.check_and_record("a", t0).allowed);
    REQUIRE(rl.check_and_record("b", t0).allowed);
    REQUIRE(rl.check_and_record("c", t0).allowed);
    REQUIRE(!rl.check_and_record("d", t0).allowed);
    REQUIRE(rl.check_and_record("d", t0 + 61s).allowed);
}

TEST_CASE("RateLimiter: bounds memory: prunes idle clients, fails closed when full") {
    RateLimiter rl(5, 60s, 1000, /*max_tracked_clients=*/2);
    auto t0 = Clock::now();
    REQUIRE(rl.check_and_record("a", t0).allowed);
    REQUIRE(rl.check_and_record("b", t0).allowed);
    REQUIRE(!rl.check_and_record("c", t0 + 1s).allowed);  // full of active clients
    REQUIRE(rl.check_and_record("c", t0 + 61s).allowed);  // a, b idle -> pruned
    REQUIRE(rl.tracked_clients() <= 2u);
}

TEST_CASE("TrustedProxy: client_key ignores forwarded headers unless trusted and peer is loopback") {
    http::request<http::string_body> req{http::verb::post, "/mcp", 11};
    req.set("CF-Connecting-IP", "9.9.9.9");
    req.set("X-Forwarded-For", "8.8.8.8, 7.7.7.7");
    auto loopback = net::ip::make_address("127.0.0.1");
    auto remote = net::ip::make_address("203.0.113.5");

    REQUIRE_EQ(client_key(loopback, req, false), std::string("127.0.0.1"));
    REQUIRE_EQ(client_key(remote, req, true), std::string("203.0.113.5"));
    REQUIRE_EQ(client_key(loopback, req, true), std::string("9.9.9.9"));

    req.erase("CF-Connecting-IP");
    REQUIRE_EQ(client_key(loopback, req, true), std::string("7.7.7.7"));
}

TEST_CASE("TrustedProxy: without MCP_TRUST_PROXY, forwarded headers are ignored") {
    // The tests run without MCP_TRUST_PROXY set.
    http::request<http::string_body> req{http::verb::get, "/", 11};
    req.set(http::field::host, "direct.example");
    req.set("X-Forwarded-Host", "spoofed.example");
    req.set("X-Forwarded-Proto", "http");
    req.set("CF-Connecting-IP", "9.9.9.9");
    const auto loopback = net::ip::make_address("127.0.0.1");

    REQUIRE(!from_trusted_proxy(loopback));
    REQUIRE_EQ(client_key(loopback, req), std::string("127.0.0.1"));
    REQUIRE_EQ(std::string(client_host(loopback, req)), std::string("direct.example"));
    REQUIRE(client_used_https(loopback, req, true));    // this connection's TLS decides
    REQUIRE(!client_used_https(loopback, req, false));
}

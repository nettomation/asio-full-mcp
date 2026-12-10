// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/http_response.hpp"

// Response builders shared by the transport, the OAuth server and plugin
// pages (http_response.hpp).

namespace {

std::string header(const HttpResponse& res, std::string_view name) {
    auto it = res.find(name);
    return it == res.end() ? std::string("<none>") : std::string(it->value());
}

std::string header(const HttpResponse& res, http::field name) {
    auto it = res.find(name);
    return it == res.end() ? std::string("<none>") : std::string(it->value());
}

std::size_t header_count(const HttpResponse& res) {
    return static_cast<std::size_t>(std::distance(res.begin(), res.end()));
}

} // namespace

TEST_CASE("HttpResponse: text_response sets status, Server, Content-Type only with a body") {
    auto res = text_response(11, http::status::forbidden, "no");
    REQUIRE(res.result() == http::status::forbidden);
    REQUIRE_EQ(res.version(), 11u);
    REQUIRE_EQ(header(res, http::field::server), std::string("Boost.Beast-MCP"));
    REQUIRE_EQ(header(res, http::field::content_type), std::string("text/plain; charset=utf-8"));
    REQUIRE_EQ(res.body(), std::string("no"));
    REQUIRE_EQ(header(res, http::field::connection), std::string("<none>"));  // keep-alive untouched

    auto empty = text_response(11, http::status::no_content);
    REQUIRE_EQ(header(empty, http::field::content_type), std::string("<none>"));
    REQUIRE_EQ(header_count(empty), 1u);  // only Server

    auto html = text_response(10, http::status::ok, "<p>x</p>", false, "text/html; charset=utf-8");
    REQUIRE_EQ(header(html, http::field::content_type), std::string("text/html; charset=utf-8"));
    REQUIRE_FALSE(html.keep_alive());
    auto closing = text_response(11, http::status::ok, "x", false);
    REQUIRE_EQ(header(closing, http::field::connection), std::string("close"));
}

TEST_CASE("HttpResponse: json_response serializes the body and sets the caching headers") {
    const json body = {{"a", 1}};
    auto plain = json_response(11, http::status::created, body);
    REQUIRE(plain.result() == http::status::created);
    REQUIRE_EQ(header(plain, http::field::server), std::string("Boost.Beast-MCP"));
    REQUIRE_EQ(header(plain, http::field::content_type), std::string("application/json"));
    REQUIRE_EQ(plain.body(), std::string("{\"a\":1}"));
    REQUIRE_EQ(header(plain, http::field::cache_control), std::string("<none>"));

    auto no_store = json_response(11, http::status::ok, body, Caching::no_store);
    REQUIRE_EQ(header(no_store, http::field::cache_control), std::string("no-store"));
    REQUIRE_EQ(header(no_store, http::field::pragma), std::string("<none>"));

    auto oauth = json_response(11, http::status::ok, body, Caching::no_store_pragma);
    REQUIRE_EQ(header(oauth, http::field::cache_control), std::string("no-store"));
    REQUIRE_EQ(header(oauth, http::field::pragma), std::string("no-cache"));

    auto metadata = json_response(11, http::status::ok, body, Caching::public_5min);
    REQUIRE_EQ(header(metadata, http::field::cache_control), std::string("public, max-age=300"));
}

TEST_CASE("HttpResponse: method_not_allowed is 405 with Allow") {
    auto res = method_not_allowed(11, "GET, POST");
    REQUIRE(res.result() == http::status::method_not_allowed);
    REQUIRE_EQ(header(res, http::field::server), std::string("Boost.Beast-MCP"));
    REQUIRE_EQ(header(res, http::field::allow), std::string("GET, POST"));
    REQUIRE_EQ(header(res, http::field::content_type), std::string("text/plain; charset=utf-8"));
    REQUIRE_EQ(res.body(), std::string("Method not allowed. Use GET, POST."));

    auto bare = method_not_allowed(11, "GET, HEAD", "");
    REQUIRE_EQ(header(bare, http::field::allow), std::string("GET, HEAD"));
    REQUIRE_EQ(header(bare, http::field::content_type), std::string("<none>"));
    REQUIRE(bare.body().empty());
}

TEST_CASE("HttpResponse: redirect sets status and Location, no body") {
    auto res = redirect(11, http::status::found, "https://client.example/cb?code=x");
    REQUIRE(res.result() == http::status::found);
    REQUIRE_EQ(header(res, http::field::server), std::string("Boost.Beast-MCP"));
    REQUIRE_EQ(header(res, http::field::location), std::string("https://client.example/cb?code=x"));
    REQUIRE(res.body().empty());
    REQUIRE_EQ(header_count(res), 2u);
    auto moved = redirect(11, http::status::moved_permanently, "https://example.org/");
    REQUIRE(moved.result() == http::status::moved_permanently);
}

TEST_CASE("HttpResponse: set_security_headers forbids caching, framing, sniffing and Referer") {
    auto res = text_response(11, http::status::ok, "x");
    set_security_headers(res);
    REQUIRE_EQ(header(res, http::field::cache_control), std::string("no-store, no-transform"));
    REQUIRE_EQ(header(res, http::field::pragma), std::string("no-cache"));
    REQUIRE_EQ(header(res, "X-Content-Type-Options"), std::string("nosniff"));
    REQUIRE_EQ(header(res, "X-Frame-Options"), std::string("DENY"));
    REQUIRE_EQ(header(res, "Referrer-Policy"), std::string("same-origin"));  // "no-referrer" -> Origin: null
    REQUIRE_EQ(header(res, "Content-Security-Policy"),
               std::string("default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
                           "form-action 'self'; frame-ancestors 'none'; base-uri 'none'"));
    set_security_headers(res, "https://claude.ai");  // replaces, never duplicates
    REQUIRE(header(res, "Content-Security-Policy").find("form-action 'self' https://claude.ai;") != std::string::npos);
    REQUIRE_EQ(res.count("Content-Security-Policy"), 1u);
}

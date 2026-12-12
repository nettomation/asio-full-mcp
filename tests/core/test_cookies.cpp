// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/cookies.hpp"

// cookies.hpp: cookie_value() parsing and set_cookie() formatting and
// validation (no header injection through names, values or paths).

namespace {

http::request<http::string_body> with_cookies(std::initializer_list<const char*> headers) {
    http::request<http::string_body> req{http::verb::get, "/", 11};
    for (const char* h : headers) req.insert(http::field::cookie, h);
    return req;
}

bool rejected(std::string_view name, std::string_view value, const CookieOptions& options = {}) {
    HttpResponse res{http::status::ok, 11};
    try {
        set_cookie(res, name, value, options);
    } catch (const std::invalid_argument&) {
        return res.count(http::field::set_cookie) == 0;  // and nothing was added
    }
    return false;
}

std::vector<std::string> set_cookie_headers(const HttpResponse& res) {
    std::vector<std::string> out;
    const auto [first, last] = res.equal_range(http::field::set_cookie);
    for (auto f = first; f != last; ++f) out.emplace_back(f->value());
    return out;
}

} // namespace

TEST_CASE("cookie_value: several cookies, several headers, whitespace, quotes") {
    const auto req = with_cookies({"a=1; sid=abc123;theme = dark ", "q=\"quoted value\"; empty=; sid=second"});
    REQUIRE_EQ(cookie_value(req, "a").value_or("?"), std::string("1"));
    REQUIRE_EQ(cookie_value(req, "sid").value_or("?"), std::string("abc123"));  // first wins
    REQUIRE_EQ(cookie_value(req, "theme").value_or("?"), std::string("dark"));
    REQUIRE_EQ(cookie_value(req, "q").value_or("?"), std::string("quoted value"));
    REQUIRE_EQ(cookie_value(req, "empty").value_or("?"), std::string(""));
    REQUIRE(!cookie_value(req, "missing"));
    REQUIRE(!cookie_value(req, ""));
    REQUIRE(!cookie_value(req, "id"));  // not a suffix match of "sid"
    REQUIRE(!cookie_value(with_cookies({}), "sid"));
    REQUIRE(!cookie_value(with_cookies({"novalue; ;;"}), "novalue"));
    REQUIRE_EQ(cookie_value(with_cookies({"\tx=1\t"}), "x").value_or("?"), std::string("1"));
    REQUIRE_EQ(cookie_value(with_cookies({"t=a=b"}), "t").value_or("?"), std::string("a=b"));
}

TEST_CASE("set_cookie: strict defaults, every option, one header per cookie") {
    HttpResponse res{http::status::ok, 11};
    set_cookie(res, "sid", "abc123");
    set_cookie(res, "pref", "x", CookieOptions{.max_age = std::chrono::hours(1), .path = "/app", .http_only = false,
                                               .secure = true, .same_site = "Lax"});
    set_cookie(res, "gone", "", CookieOptions{.max_age = std::chrono::seconds(0)});
    set_cookie(res, "cross", "1", CookieOptions{.max_age = std::nullopt, .path = "", .http_only = true,
                                                .secure = true, .same_site = "None"});
    REQUIRE(set_cookie_headers(res) == std::vector<std::string>({
        "sid=abc123; Path=/; HttpOnly; SameSite=Strict",
        "pref=x; Max-Age=3600; Path=/app; Secure; SameSite=Lax",
        "gone=; Max-Age=0; Path=/; HttpOnly; SameSite=Strict",
        "cross=1; Secure; HttpOnly; SameSite=None",
    }));
    // Round trip: what we set is what cookie_value() reads back.
    const auto req = with_cookies({"sid=abc123; pref=x"});
    REQUIRE_EQ(cookie_value(req, "pref").value_or("?"), std::string("x"));
}

TEST_CASE("set_cookie: header injection and invalid characters are rejected") {
    // Names: RFC 7230 tokens only.
    for (const char* name : {"", "a b", "a;b", "a=b", "a\r\nSet-Cookie: x", "a\nb", "a\"b", "a,b", "(a)"}) {
        REQUIRE(rejected(name, "v"));
    }
    // Values: RFC 6265 cookie-octets only.
    for (const char* value : {"a;b", "a b", "a\r\nX-Injected: 1", "a\rb", "a\nb", "a,b", "\"q\"", "a\\b", "a\tb"}) {
        REQUIRE(rejected("n", value));
    }
    REQUIRE(rejected("n", std::string_view("a\0b", 3)));
    REQUIRE(rejected("n", "caf\xc3\xa9"));  // non-ASCII: encode it first
    // Attributes.
    REQUIRE(rejected("n", "v", CookieOptions{.path = "/a; Domain=evil.example"}));
    REQUIRE(rejected("n", "v", CookieOptions{.path = "/a\r\nX: 1"}));
    REQUIRE(rejected("n", "v", CookieOptions{.same_site = "Strict\r\nX: 1"}));
    REQUIRE(rejected("n", "v", CookieOptions{.same_site = "strictly"}));
    REQUIRE(rejected("n", "v", CookieOptions{.secure = false, .same_site = "None"}));
    // Allowed edge characters.
    REQUIRE(!rejected("__Host-n.x_y~z!", "a=b/c:d?e[f]{g}+-.~!#$%&'()*<>@^_`|"));
}

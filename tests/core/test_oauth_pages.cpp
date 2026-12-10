// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_env.hpp"
#include "oauth/pages.hpp"

#include <string>

// Page helpers of the core OAuth server (oauth/pages.hpp, asio_full_mcp/html_page.hpp): the form parser,
// the security headers, the generic sign-in page, and the limits of the
// "Try the demo" button (OAuthProvider::demo).

TEST_CASE("Pages: form_field decodes application/x-www-form-urlencoded values") {
    const std::string body = "username=a%40b.example&password=p%2Bw+x%zz&empty=&last=%41";
    REQUIRE_EQ(mcp_oauth::form_field(body, "username"), std::string("a@b.example"));
    REQUIRE_EQ(mcp_oauth::form_field(body, "password"), std::string("p+w x%zz"));  // bad escape kept as-is
    REQUIRE_EQ(mcp_oauth::form_field(body, "empty"), std::string(""));
    REQUIRE_EQ(mcp_oauth::form_field(body, "last"), std::string("A"));             // escape at the very end
    REQUIRE_EQ(mcp_oauth::form_field(body, "missing"), std::string(""));
    REQUIRE_EQ(mcp_oauth::form_field(body, "user"), std::string(""));              // no prefix match
}

TEST_CASE("Pages: security headers; the sign-in form may redirect to the client") {
    auto res = mcp_oauth::page_response(11, http::status::ok, true, "<html><body>x</body></html>");
    REQUIRE_EQ(std::string(res[http::field::cache_control]), std::string("no-store, no-transform"));
    REQUIRE(res.body().find("<body><!--email_off-->") != std::string::npos);
    REQUIRE(res.body().find("<!--/email_off--></body>") != std::string::npos);
    REQUIRE(std::string(res["Content-Security-Policy"]).find("form-action 'self';") != std::string::npos);
    auto signin = mcp_oauth::page_response(11, http::status::ok, true, "x", "https://claude.ai");
    REQUIRE(std::string(signin["Content-Security-Policy"]).find("form-action 'self' https://claude.ai;") != std::string::npos);
    REQUIRE_EQ(std::string(res["X-Frame-Options"]), std::string("DENY"));
}

TEST_CASE("Pages: generic sign-in page without provider texts") {
    mcp_oauth::SignInPageView v;
    v.client_name = "App";
    v.client_host = "app.example";
    const std::vector<mcp_oauth::SignInField> fields = {{"code", "Access code", "password", "off", 64, ""}};
    const std::string html = mcp_oauth::render_sign_in_page(mcp_oauth::SignInTexts{}, fields, v);
    REQUIRE(html.find("<title>Sign in</title>") != std::string::npos);
    REQUIRE(html.find("wants to connect to this server.") != std::string::npos);
    REQUIRE(html.find("<label>Access code</label><input type=\"password\" name=\"code\"") != std::string::npos);
    REQUIRE(html.find("Sign in and allow</button>") != std::string::npos);
    REQUIRE(html.find("</body></html>") != std::string::npos);
}

TEST_CASE("OAuth: demo sign-ins have a global per-minute cap") {
    // Every demo sign-in creates demo state, so all clients together get
    // MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE of them (default 30).
    asio_full_mcp::testing::unset_env("MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE");
    const auto t = RateLimiter::Clock::now();
    {
        RateLimiter def = mcp_oauth::make_demo_sign_in_limiter();
        for (int i = 0; i < 30; ++i) REQUIRE(def.check_and_record("demo", t).allowed);  // default 30
        auto refused = def.check_and_record("demo", t);
        REQUIRE(!refused.allowed);
        REQUIRE(refused.retry_after.count() <= 60);
        REQUIRE(def.check_and_record("demo", t + std::chrono::seconds(61)).allowed);  // next minute
    }
    asio_full_mcp::testing::set_env("MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE", "3");
    RateLimiter three = mcp_oauth::make_demo_sign_in_limiter();
    for (int i = 0; i < 3; ++i) REQUIRE(three.check_and_record("demo", t).allowed);
    REQUIRE(!three.check_and_record("demo", t).allowed);
    asio_full_mcp::testing::unset_env("MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE");
}

TEST_CASE("OAuth: demo button has its own per-client limit, not the global sign-in budget") {
    // 150 different demo visitors in one window: the global sign-in limit
    // (MCP_OAUTH_LOGIN_GLOBAL_MAX, default 100 per window) must not refuse
    // them, so a demo surge can't lock credential sign-ins out...
    const auto t = RateLimiter::Clock::now();
    auto& demo = mcp_oauth::demo_client_limiter();
    REQUIRE(&demo != &mcp_oauth::sign_in_limiter());
    for (int i = 0; i < 150; ++i) {
        REQUIRE(demo.check_and_record("demo-visitor-" + std::to_string(i), t).allowed);
    }
    // ...but one visitor is still limited (per-client max from the sign-in settings).
    bool refused = false;
    for (int i = 0; i < 100000 && !refused; ++i) refused = !demo.check_and_record("demo-visitor-0", t).allowed;
    REQUIRE(refused);
}

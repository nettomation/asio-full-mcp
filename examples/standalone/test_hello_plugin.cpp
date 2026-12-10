// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

// Tests of the hello plugin with asio_full_mcp::testing: the test framework
// (TEST_CASE / REQUIRE, main() comes with the library) and the test helpers.
// Built against the installed package exactly like the server.
#include <asio_full_mcp/testing/test_framework.hpp>
#include <asio_full_mcp/testing/test_helpers.hpp>
#include <asio_full_mcp/testing/oauth_test_helpers.hpp>
#include <asio_full_mcp/testing/access_tokens.hpp>
#include <asio_full_mcp/oauth_provider.hpp>

namespace {

json call_hello(const json& arguments) {
    return {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
            {"params", {{"name", "hello"}, {"arguments", arguments}}}};
}

}  // namespace

TEST_CASE("hello: greets the given name") {
    auto state = asio_full_mcp::testing::make_server();
    json response = asio_full_mcp::testing::dispatch(*state, call_hello({{"name", "MCP"}}));
    REQUIRE(response.contains("result"));
    REQUIRE_EQ(response["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, MCP!"));
}

TEST_CASE("hello: a missing name is refused by the tool's input schema") {
    auto state = asio_full_mcp::testing::make_server();
    json response = asio_full_mcp::testing::dispatch(*state, call_hello(json::object()));
    const bool refused = response.contains("error") ||
                         (response.contains("result") && response["result"].value("isError", false));
    REQUIRE(refused);
}

TEST_CASE("hello: the tool is gone when its plugin is disabled") {
    auto state = asio_full_mcp::testing::make_server({"hello"});
    REQUIRE(state->tools.find_tool("hello") == nullptr);
}

TEST_CASE("hello: over Streamable HTTP on a loopback port") {
    asio_full_mcp::testing::oauth::LoopbackServer server(asio_full_mcp::testing::make_server());
    auto init = server.post_mcp(asio_full_mcp::testing::oauth::kInitialize, "");
    REQUIRE_EQ(init.result(), http::status::ok);
    const std::string session = asio_full_mcp::testing::oauth::header(init, "Mcp-Session-Id");
    REQUIRE(!session.empty());
    auto res = server.post_mcp(call_hello({{"name", "HTTP"}}), "", session);
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE(res.body().find("Hello, HTTP!") != std::string::npos);
}

// A plugin with its own sign-in (an OAuthProvider) reads the signed-in user
// with signed_in_subject(ctx). Its tests need no sign-in: make_access_token()
// seals an access token for any subject, exactly as the server issues them.
TEST_CASE("signed-in tools: a test access token carries the subject") {
    asio_full_mcp::testing::oauth::TestKey key;  // MCP_OAUTH_TOKEN_KEY for this test
    auto state = asio_full_mcp::testing::make_server();
    state->tools.register_tool({
        .name = "whoami",
        .description = "The signed-in account",
        .input_schema = {{"type", "object"}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            auto subject = mcp_oauth::signed_in_subject(ctx);
            co_return ToolRegistry::make_text_result(subject ? subject->value("account", "") : "nobody");
        },
    });
    const json call = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                       {"params", {{"name", "whoami"}, {"arguments", json::object()}}}};
    const std::string token = asio_full_mcp::testing::make_access_token({{"account", "acc-1"}});
    json signed_in = asio_full_mcp::testing::dispatch(*state, call, {.bearer_token = token});
    REQUIRE_EQ(signed_in["result"]["content"][0]["text"].get<std::string>(), std::string("acc-1"));
    json anonymous = asio_full_mcp::testing::dispatch(*state, call);
    REQUIRE_EQ(anonymous["result"]["content"][0]["text"].get<std::string>(), std::string("nobody"));
}

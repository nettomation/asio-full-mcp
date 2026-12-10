// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

// Tests of the hello plugin with asio_full_mcp::testing: the test framework
// (TEST_CASE / REQUIRE, main() comes with the library) and the test helpers.
// Built against the installed package exactly like the server.
#include <asio_full_mcp/testing/test_framework.hpp>
#include <asio_full_mcp/testing/test_helpers.hpp>
#include <asio_full_mcp/testing/oauth_test_helpers.hpp>

namespace {

json call_hello(const json& arguments) {
    return {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
            {"params", {{"name", "hello"}, {"arguments", arguments}}}};
}

}  // namespace

TEST_CASE("hello: greets the given name") {
    auto state = mcp_test::make_server();
    json response = mcp_test::dispatch(*state, call_hello({{"name", "MCP"}}));
    REQUIRE(response.contains("result"));
    REQUIRE_EQ(response["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, MCP!"));
}

TEST_CASE("hello: a missing name is refused by the tool's input schema") {
    auto state = mcp_test::make_server();
    json response = mcp_test::dispatch(*state, call_hello(json::object()));
    const bool refused = response.contains("error") ||
                         (response.contains("result") && response["result"].value("isError", false));
    REQUIRE(refused);
}

TEST_CASE("hello: the tool is gone when its plugin is disabled") {
    auto state = mcp_test::make_server({"hello"});
    REQUIRE(state->tools.find_tool("hello") == nullptr);
}

TEST_CASE("hello: over Streamable HTTP on a loopback port") {
    oauth_test::LoopbackServer server(mcp_test::make_server());
    auto init = server.post_mcp(oauth_test::kInitialize, "");
    REQUIRE_EQ(init.result(), http::status::ok);
    const std::string session = oauth_test::header(init, "Mcp-Session-Id");
    REQUIRE(!session.empty());
    auto res = server.post_mcp(call_hello({{"name", "HTTP"}}), "", session);
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE(res.body().find("Hello, HTTP!") != std::string::npos);
}

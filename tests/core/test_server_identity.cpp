// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "dispatcher.hpp"
#include "asio_full_mcp/server_identity.hpp"
#include "asio_full_mcp/version.hpp"

// Server identity (server_identity.hpp): library default, plugin-set
// (first wins), application override, and that initialize, server/discover
// and 2026-07-28 result _meta all report it.

namespace {

template <typename T>
T run_id(net::awaitable<T> aw) {
    net::io_context ioc;
    std::optional<T> result;
    net::co_spawn(ioc, std::move(aw), [&](std::exception_ptr ep, T value) {
        if (ep) std::rethrow_exception(ep);
        result = std::move(value);
    });
    ioc.run();
    return std::move(*result);
}

json initialize_info(McpServerState& state) {
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                {"params", {{"protocolVersion", "2025-11-25"}}}};
    json res = run_id(dispatch_mcp_request(req, state));
    return res["result"]["serverInfo"];
}

json discover_info(McpServerState& state) {
    json req = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "server/discover"}, {"params", json::object()}};
    json res = run_id(dispatch_mcp_request(req, state));
    return res["result"]["_meta"]["io.modelcontextprotocol/serverInfo"];
}

// Clears the application identity when a test ends, also on failure.
struct AppIdentityGuard {
    AppIdentityGuard() { asio_full_mcp::clear_server_identity(); }
    ~AppIdentityGuard() { asio_full_mcp::clear_server_identity(); }
};

} // namespace

TEST_CASE("Identity: library version comes from the project version") {
    REQUIRE_EQ(std::string(asio_full_mcp::library_version()), std::string(ASIO_FULL_MCP_VERSION));
    const std::string expected = std::to_string(ASIO_FULL_MCP_VERSION_MAJOR) + "." +
                                 std::to_string(ASIO_FULL_MCP_VERSION_MINOR) + "." +
                                 std::to_string(ASIO_FULL_MCP_VERSION_PATCH);
    REQUIRE_EQ(std::string(ASIO_FULL_MCP_VERSION), expected);
}

TEST_CASE("Identity: default is the library name and version, nothing else") {
    McpServerState state;
    const json expected = {{"name", "asio-full-mcp"}, {"version", std::string(asio_full_mcp::library_version())}};
    REQUIRE_EQ(state.server_info, expected);
    REQUIRE_EQ(initialize_info(state), expected);
    REQUIRE_EQ(discover_info(state), expected);
}

TEST_CASE("Identity: a plugin's identity shows in initialize and server/discover") {
    McpServerState state;
    const ServerIdentity identity{
        .name = "weather-station",
        .version = "2.3.4",
        .title = "Weather Station",
        .website_url = "https://example.com/weather",
        .icons = json::array({{{"src", "data:image/png;base64,AAAA"}, {"mimeType", "image/png"}}}),
    };
    REQUIRE(state.set_server_identity(identity));
    const json expected = {{"name", "weather-station"}, {"version", "2.3.4"}, {"title", "Weather Station"},
                           {"websiteUrl", "https://example.com/weather"},
                           {"icons", json::array({{{"src", "data:image/png;base64,AAAA"}, {"mimeType", "image/png"}}})}};
    REQUIRE_EQ(initialize_info(state), expected);
    REQUIRE_EQ(discover_info(state), expected);
}

TEST_CASE("Identity: the first plugin that sets an identity wins") {
    McpServerState state;
    const ServerIdentity first{.name = "first", .version = "1"};
    const ServerIdentity second{.name = "second", .version = "2", .title = "Second"};
    REQUIRE(state.set_server_identity(first));
    REQUIRE_FALSE(state.set_server_identity(second));
    const json expected = {{"name", "first"}, {"version", "1"}};
    REQUIRE_EQ(initialize_info(state), expected);
}

TEST_CASE("Identity: empty fields are left out, empty name/version use the default") {
    McpServerState state;
    const ServerIdentity partial{.title = "Only a title"};
    REQUIRE(state.set_server_identity(partial));
    const json expected = {{"name", "asio-full-mcp"}, {"version", std::string(asio_full_mcp::library_version())},
                           {"title", "Only a title"}};
    REQUIRE_EQ(initialize_info(state), expected);
}

TEST_CASE("Identity: the application's identity overrides every plugin") {
    AppIdentityGuard guard;
    REQUIRE_FALSE(asio_full_mcp::app_server_identity().has_value());
    asio_full_mcp::set_server_identity({.name = "my-app", .version = "9.9.9", .title = "My App"});
    // Plugins linked into the test binary may set their own identity while
    // build_default_server() applies them; the application's comes last.
    auto state = build_default_server(1, false, true);
    const json expected = {{"name", "my-app"}, {"version", "9.9.9"}, {"title", "My App"}};
    REQUIRE_EQ(initialize_info(*state), expected);
    REQUIRE_EQ(discover_info(*state), expected);
    asio_full_mcp::clear_server_identity();
    REQUIRE_FALSE(asio_full_mcp::app_server_identity().has_value());
}

TEST_CASE("Identity: without an application identity, build_default_server keeps the plugin's") {
    AppIdentityGuard guard;
    auto with_app = [] {
        asio_full_mcp::set_server_identity({.name = "my-app", .version = "1"});
        auto s = build_default_server(1, false, true);
        asio_full_mcp::clear_server_identity();
        return s->server_info;
    }();
    auto without_app = build_default_server(1, false, true)->server_info;
    REQUIRE(with_app != without_app);
    REQUIRE(without_app["name"].get<std::string>() != std::string("my-app"));
}

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "dispatcher.hpp"
#include "stats_routes.hpp"
#include "asio_full_mcp/testing/test_env.hpp"

#include <cstdlib>

// Usage statistics (server_stats.hpp, stats_routes.hpp): counting, the
// local-only /stats and /stats.json pages, no personal data. With a
// test-local plugin.

namespace {

template <typename T>
T run(net::awaitable<T> aw) {
    net::io_context ioc;
    std::optional<T> out;
    net::co_spawn(ioc, std::move(aw), [&](std::exception_ptr e, T v) {
        if (e) std::rethrow_exception(e);
        out = std::move(v);
    });
    ioc.run();
    return std::move(*out);
}

using Headers = std::vector<std::pair<std::string, std::string>>;

http::response<http::string_body> get(const McpServerState& state, const std::string& path,
                                      const std::string& peer = "127.0.0.1", const Headers& headers = {}) {
    http::request<http::string_body> req{http::verb::get, path, 11};
    for (const auto& [k, v] : headers) req.set(k, v);
    const auto* handler = state.http_routes.find(path);
    REQUIRE(handler != nullptr);
    return run((*handler)(HttpRouteRequest{req, net::ip::make_address(peer), true}));
}

json call_tool(const McpServerState& state, const std::string& tool, json args, const std::string& token = "") {
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                {"params", {{"name", tool}, {"arguments", std::move(args)}}}};
    return run(dispatch_mcp_request(req, state, nullptr, "s1", token));
}

// A test-local plugin: one tool that always fails, one with a required
// argument, and a stats section.
void register_fake_stats_plugin(McpServerState& state) {
    state.tools.register_tool({
        .name = "fake_fails",
        .description = "Always answers with an error result",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("not signed in", true);
        },
    });
    state.tools.register_tool({
        .name = "fake_typed",
        .description = "Needs an integer n",
        .input_schema = {{"type", "object"},
                         {"properties", {{"n", {{"type", "integer"}}}}},
                         {"required", json::array({"n"})}},
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("ok");
        },
    });
    state.stats.add_section("fake_plugin", [] { return json{{"widgets", 3}}; });
}

std::shared_ptr<McpServerState> make_stats_server() {
    auto state = std::make_shared<McpServerState>();
    state->wire_list_changed_notifications();
    register_stats_routes(*state);
    register_fake_stats_plugin(*state);
    return state;
}

} // namespace

TEST_CASE("Stats: tool calls per tool, errors and plugin sections") {
    ServerStats stats;
    stats.record_tool_call("a", false);
    stats.record_tool_call("a", true);
    stats.record_tool_call("b", false);
    stats.add_section("plugin", [] { return json{{"widgets", 3}}; });
    json s = stats.snapshot();
    REQUIRE_EQ(s["tool_calls"]["total"].get<int>(), 3);
    REQUIRE_EQ(s["tool_calls"]["errors"].get<int>(), 1);
    REQUIRE_EQ(s["tool_calls"]["by_tool"]["a"]["calls"].get<int>(), 2);
    REQUIRE_EQ(s["tool_calls"]["by_tool"]["a"]["errors"].get<int>(), 1);
    REQUIRE_EQ(s["plugin"]["widgets"].get<int>(), 3);
}

TEST_CASE("Stats: /stats.json counts sessions and tool calls through the dispatcher") {
    auto state = make_stats_server();
    REQUIRE(!state->sessions.create_session("2025-11-25", json::object()).empty());
    REQUIRE(!state->sessions.create_session("2025-11-25", json::object()).empty());

    // A tool that answers with an error result.
    call_tool(*state, "fake_fails", json::object());
    // Invalid arguments are counted as errors too.
    call_tool(*state, "fake_typed", json::object());

    auto res = get(*state, "/stats.json");
    REQUIRE(res.result() == http::status::ok);
    REQUIRE_EQ(std::string(res[http::field::content_type]), std::string("application/json"));
    json s = json::parse(res.body());
    REQUIRE_EQ(s["sessions"]["open"].get<int>(), 2);
    REQUIRE_EQ(s["sessions"]["opened_since_start"].get<int>(), 2);
    REQUIRE_EQ(s["tool_calls"]["total"].get<int>(), 2);
    REQUIRE_EQ(s["tool_calls"]["errors"].get<int>(), 2);
    REQUIRE_EQ(s["tool_calls"]["by_tool"]["fake_typed"]["calls"].get<int>(), 1);
    REQUIRE(s.contains("uptime_seconds"));
    REQUIRE_EQ(s["fake_plugin"]["widgets"].get<int>(), 3);

    auto page = get(*state, "/stats");
    REQUIRE(page.result() == http::status::ok);
    REQUIRE(page.body().find("Server statistics") != std::string::npos);
    REQUIRE(page.body().find("fake_fails") != std::string::npos);

    // The one-line log record has the same numbers.
    REQUIRE(stats_log_line(*state).rfind("stats {", 0) == 0);
}

TEST_CASE("Stats: only for direct requests on this machine, hidden otherwise") {
    asio_full_mcp::testing::unset_env("MCP_STATS");
    auto state = build_default_server(1, false, true);
    REQUIRE(get(*state, "/stats").result() == http::status::ok);
    REQUIRE(get(*state, "/stats.json", "::1").result() == http::status::ok);

    // Through Cloudflare Tunnel or another local proxy, or from another host:
    // the same 404 as an unknown path.
    const std::vector<std::pair<std::string, Headers>> forwarded = {
        {"127.0.0.1", {{"CF-Connecting-IP", "203.0.113.7"}}},
        {"127.0.0.1", {{"CF-Ray", "abc"}}},
        {"127.0.0.1", {{"X-Forwarded-For", "203.0.113.7"}}},
        {"127.0.0.1", {{"X-Real-IP", "203.0.113.7"}}},
        {"127.0.0.1", {{"Forwarded", "for=203.0.113.7"}}},
        {"10.0.0.5", {}},
    };
    for (const auto& [peer, headers] : forwarded) {
        for (const std::string path : {"/stats", "/stats.json"}) {
            auto res = get(*state, path, peer, headers);
            REQUIRE(res.result() == http::status::not_found);
            REQUIRE(res.body().rfind("Endpoint not found. Available: /mcp", 0) == 0);
            REQUIRE(res.body().find("stats") == std::string::npos);
        }
    }
    // Not in the list of endpoints that 404 answers show.
    for (const auto& p : state->http_routes.paths()) REQUIRE(p.find("stats") == std::string::npos);
}

TEST_CASE("Stats: MCP_STATS=0 turns the pages and the log line off") {
    asio_full_mcp::testing::set_env("MCP_STATS", "0");
    auto state = build_default_server(1, false, true);
    REQUIRE(state->http_routes.find("/stats") == nullptr);
    REQUIRE(state->http_routes.find("/stats.json") == nullptr);
    REQUIRE_EQ(stats_log_interval().count(), 0L);
    asio_full_mcp::testing::unset_env("MCP_STATS");
    asio_full_mcp::testing::set_env("MCP_STATS_LOG_MINUTES", "5");
    REQUIRE_EQ(stats_log_interval().count(), 5L);
    asio_full_mcp::testing::unset_env("MCP_STATS_LOG_MINUTES");
    REQUIRE_EQ(stats_log_interval().count(), 60L);
}

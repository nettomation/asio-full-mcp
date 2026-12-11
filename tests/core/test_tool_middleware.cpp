// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/testing/test_env.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

// Tool-call middleware (ToolRegistry::add_middleware): order, short-circuit,
// changed arguments and results, exceptions, progress, elicitation in both
// revisions, a middleware from a plugin function, and that a server without
// middleware answers exactly as before.

namespace {

using asio_full_mcp::testing::dispatch;

json call(const std::string& tool, json args, int id = 1) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
            {"params", {{"name", tool}, {"arguments", std::move(args)}}}};
}

std::string text_of(const json& response) {
    json r = response;
    return r["result"]["content"][0]["text"].get<std::string>();
}

// "echo_args": returns its arguments as text and counts its runs.
int& echo_runs() {
    static int n = 0;
    return n;
}

std::shared_ptr<McpServerState> make_test_server() {
    echo_runs() = 0;
    auto state = asio_full_mcp::testing::make_server({"call_log"});
    state->tools.register_tool({
        .name = "echo_args",
        .description = "Returns its arguments",
        .input_schema = {{"type", "object"}, {"properties", {{"x", {{"type", "integer"}}}}}},
        .handler = [](const json& args, const ToolContext&) -> net::awaitable<json> {
            ++echo_runs();
            co_return ToolRegistry::make_text_result(args.dump());
        },
    });
    return state;
}

// A middleware that records "<tag> before" / "<tag> after" around next().
ToolMiddleware recorder(std::vector<std::string>& log, std::string tag) {
    return [&log, tag](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        log.push_back(tag + " before " + c.name());
        json r = co_await next(std::move(c), ctx);
        log.push_back(tag + " after");
        co_return r;
    };
}

} // namespace

TEST_CASE("Middleware: three run in registration order, first added outermost") {
    auto state = make_test_server();
    std::vector<std::string> log;
    state->tools.add_middleware(recorder(log, "A"));
    state->tools.add_middleware(recorder(log, "B"));
    state->tools.add_middleware(recorder(log, "C"));
    json r = dispatch(*state, call("echo_args", {{"x", 1}}));
    REQUIRE_EQ(text_of(r), std::string(R"({"x":1})"));
    const std::vector<std::string> expected = {"A before echo_args", "B before echo_args", "C before echo_args",
                                               "C after", "B after", "A after"};
    REQUIRE(log == expected);
    REQUIRE_EQ(echo_runs(), 1);
}

TEST_CASE("Middleware: short-circuit returns its own result and the tool does not run") {
    auto state = make_test_server();
    state->tools.add_middleware([](ToolCallInfo, const ToolContext&, ToolNext) -> net::awaitable<json> {
        co_return ToolRegistry::make_text_result("denied", true);
    });
    json r = dispatch(*state, call("echo_args", {{"x", 1}}));
    REQUIRE_EQ(text_of(r), std::string("denied"));
    REQUIRE(r["result"].value("isError", false));
    REQUIRE_EQ(echo_runs(), 0);
}

TEST_CASE("Middleware: changed arguments reach the tool, changed results reach the client") {
    auto state = make_test_server();
    state->tools.add_middleware([](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        c.arguments["x"] = c.arguments.value("x", 0) + 41;
        c.arguments["added"] = "by middleware";  // not validated again
        json r = co_await next(std::move(c), ctx);
        r["content"].push_back({{"type", "text"}, {"text", "after"}});
        co_return r;
    });
    json r = dispatch(*state, call("echo_args", {{"x", 1}}));
    REQUIRE_EQ(text_of(r), std::string(R"({"added":"by middleware","x":42})"));
    REQUIRE_EQ(r["result"]["content"][1]["text"].get<std::string>(), std::string("after"));
}

TEST_CASE("Middleware: sees the tool definition and the caller's context") {
    auto state = make_test_server();
    std::string seen;
    state->tools.add_middleware([&seen](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        seen = c.tool->description + "|" + ctx.session_id() + "|" + ctx.bearer_token();
        co_return co_await next(std::move(c), ctx);
    });
    dispatch(*state, call("echo_args", json::object()), {.session_id = "sess-1", .bearer_token = "tok"});
    REQUIRE_EQ(seen, std::string("Returns its arguments|sess-1|tok"));
}

TEST_CASE("Middleware: unknown tools and invalid arguments never reach it") {
    auto state = make_test_server();
    int runs = 0;
    state->tools.add_middleware([&runs](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        ++runs;
        co_return co_await next(std::move(c), ctx);
    });
    json unknown = dispatch(*state, call("no_such_tool", json::object()));
    REQUIRE_EQ(unknown["error"]["code"].get<int>(), -32602);
    json invalid = dispatch(*state, call("echo_args", {{"x", "not a number"}}));
    REQUIRE(invalid["result"].value("isError", false));
    REQUIRE_EQ(runs, 0);
}

TEST_CASE("Middleware: an exception becomes the usual error and the server keeps working") {
    auto state = make_test_server();
    bool fail = true;
    state->tools.add_middleware([&fail](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        if (fail) throw std::runtime_error("middleware broke");
        co_return co_await next(std::move(c), ctx);
    });
    json r = dispatch(*state, call("echo_args", {{"x", 1}}));
    REQUIRE_EQ(r["error"]["code"].get<int>(), -32603);
    REQUIRE_EQ(echo_runs(), 0);
    fail = false;
    REQUIRE_EQ(text_of(dispatch(*state, call("echo_args", {{"x", 2}}, 2))), std::string(R"({"x":2})"));
}

TEST_CASE("Middleware: statistics count the final result of the chain") {
    auto state = make_test_server();
    state->tools.add_middleware([](ToolCallInfo, const ToolContext&, ToolNext) -> net::awaitable<json> {
        co_return ToolRegistry::make_text_result("denied", true);
    });
    dispatch(*state, call("echo_args", json::object()));
    json stats = state->stats.snapshot();
    REQUIRE_EQ(stats["tool_calls"]["by_tool"]["echo_args"]["errors"].get<std::uint64_t>(), std::uint64_t(1));
}

TEST_CASE("Middleware: none registered -> the same response as calling the handler directly") {
    auto plain = make_test_server();
    auto wrapped = make_test_server();
    wrapped->tools.add_middleware([](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        co_return co_await next(std::move(c), ctx);
    });
    REQUIRE(!plain->tools.has_middleware());
    for (const json& req : {call("echo_args", {{"x", 7}}), call("multiply", {{"a", 6}, {"b", 7}}),
                            call("echo_args", {{"x", "bad"}})}) {
        REQUIRE_EQ(dispatch(*plain, req).dump(), dispatch(*wrapped, req).dump());
    }
    REQUIRE_EQ(dispatch(*plain, call("multiply", {{"a", 6}, {"b", 7}})).dump(),
               std::string(R"({"id":1,"jsonrpc":"2.0","result":{"content":[{"text":"42.000000","type":"text"}]}})"));
}

TEST_CASE("Middleware: progress flows through, post-processing runs after the final result") {
    auto state = make_test_server();
    state->tools.register_tool({
        .name = "stepper",
        .description = "Reports two steps",
        .input_schema = {{"type", "object"}},
        .streams_progress = true,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            co_await ctx.report_progress(1, 2, "one");
            co_await ctx.report_progress(2, 2, "two");
            co_return ToolRegistry::make_text_result("done");
        },
    });
    std::vector<std::string> events;
    state->tools.add_middleware([&events](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        events.push_back("before");
        json r = co_await next(std::move(c), ctx);
        events.push_back("after");
        co_return r;
    });
    ToolContext::ProgressCallback progress = [&events](double, double, std::string m) -> net::awaitable<void> {
        events.push_back(m);
        co_return;
    };
    json r = dispatch(*state, call("stepper", json::object()), {.progress = progress});
    REQUIRE_EQ(text_of(r), std::string("done"));
    const std::vector<std::string> expected = {"before", "one", "two", "after"};
    REQUIRE(events == expected);
}

TEST_CASE("Middleware: elicitation (2025-11-25) and MRTR retries (2026-07-28) pass through") {
    auto state = make_test_server();
    int runs = 0;
    state->tools.add_middleware([&runs](ToolCallInfo c, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
        ++runs;
        co_return co_await next(std::move(c), ctx);
    });
    // 2025-11-25: elicitation/create in the middle of the call.
    ToolContext::ElicitCallback answer = [](std::string, json) -> net::awaitable<ElicitResult> {
        co_return ElicitResult{"accept", {{"name", "Ada"}}};
    };
    json legacy = dispatch(*state, call("greet_me", json::object()), {.elicit = answer});
    REQUIRE(text_of(legacy).find("Ada") != std::string::npos);
    REQUIRE_EQ(runs, 1);

    // 2026-07-28: the first call returns the questions, the retry runs the
    // whole chain again. requestState is sealed with the token key.
    asio_full_mcp::testing::set_env("MCP_OAUTH_TOKEN_KEY", std::string(64, 'd').c_str());  // test-only key
    json first_req = call("greet_me", json::object(), 2);
    first_req["params"]["_meta"] = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                                    {"io.modelcontextprotocol/clientCapabilities",
                                     {{"elicitation", {{"form", json::object()}}}}}};
    json first = dispatch(*state, first_req);
    REQUIRE_EQ(first["result"]["resultType"].get<std::string>(), std::string("input_required"));
    REQUIRE_EQ(runs, 2);
    json retry = first_req;
    retry["id"] = 3;
    const std::string key = first["result"]["inputRequests"].begin().key();
    retry["params"]["inputResponses"] = {{key, {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}};
    retry["params"]["requestState"] = first["result"]["requestState"];
    json second = dispatch(*state, retry);
    REQUIRE(text_of(second).find("Ada") != std::string::npos);
    asio_full_mcp::testing::unset_env("MCP_OAUTH_TOKEN_KEY");
    REQUIRE_EQ(runs, 3);
}

TEST_CASE("Middleware: a plugin function adds it; adding after the first call throws") {
    auto state = make_test_server();
    std::vector<std::string> log;
    PluginRegistry::PluginFn plugin = [&log](McpServerState& s) { s.tools.add_middleware(recorder(log, "P")); };
    plugin(*state);
    dispatch(*state, call("echo_args", json::object()));
    REQUIRE_EQ(log.size(), std::size_t(2));
    bool threw = false;
    try {
        state->tools.add_middleware(recorder(log, "late"));
    } catch (const std::logic_error&) {
        threw = true;
    }
    REQUIRE(threw);
}

TEST_CASE("Middleware: the example call_log plugin wraps calls only when CALL_LOG is set") {
    asio_full_mcp::testing::unset_env("CALL_LOG");
    auto quiet = asio_full_mcp::testing::make_server();
    REQUIRE(!quiet->tools.has_middleware());
    asio_full_mcp::testing::set_env("CALL_LOG", "1");
    auto logged = asio_full_mcp::testing::make_server();
    asio_full_mcp::testing::unset_env("CALL_LOG");
    REQUIRE(logged->tools.has_middleware());
    json r = dispatch(*logged, call("multiply", {{"a", 2}, {"b", 3}}));
    REQUIRE_EQ(text_of(r), std::string("6.000000"));
}

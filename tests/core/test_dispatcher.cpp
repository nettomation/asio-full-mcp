// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "protocol_version.hpp"
#include "dispatcher.hpp"

template <typename T>
static T run_awaitable(net::awaitable<T> aw) {
    net::io_context ioc;
    std::optional<T> result;
    net::co_spawn(ioc, std::move(aw), [&](std::exception_ptr ep, T value) {
        if (ep) std::rethrow_exception(ep);
        result = std::move(value);
    });
    ioc.run();
    return std::move(*result);
}

static void add_echo_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "echo",
        .description = "Echoes the given text",
        .input_schema = {
            {"type", "object"},
            {"properties", {{"text", {{"type", "string"}}}}},
            {"required", json::array({"text"})}
        },
        .handler = [](const json& args, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result(args.value("text", ""));
        }
    });
}


TEST_CASE("make_rpc_error builds a well-formed JSON-RPC error object") {
    json err = make_rpc_error(json(5), -32601, "Method not found");
    REQUIRE_EQ(err["jsonrpc"].get<std::string>(), std::string("2.0"));
    REQUIRE_EQ(err["id"].get<int>(), 5);
    REQUIRE_EQ(err["error"]["code"].get<int>(), -32601);
    REQUIRE_EQ(err["error"]["message"].get<std::string>(), std::string("Method not found"));
}

TEST_CASE("dispatch_mcp_request: initialize negotiates the protocol version") {
    McpServerState state;
    auto answer = [&](json params) {
        json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", params}};
        return run_awaitable(dispatch_mcp_request(req, state))["result"]["protocolVersion"].get<std::string>();
    };
    // A revision we speak is echoed; anything else gets our newest.
    for (const char* v : {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"}) {
        REQUIRE_EQ(answer({{"protocolVersion", v}}), std::string(v));
    }
    REQUIRE_EQ(answer({{"protocolVersion", "2099-01-01"}}), std::string(kLatestProtocolVersion));
    REQUIRE_EQ(answer({{"protocolVersion", 5}}), std::string(kLatestProtocolVersion));
    REQUIRE_EQ(answer(json::object()), std::string(kLatestProtocolVersion));
    REQUIRE_EQ(kLatestProtocolVersion, std::string_view("2025-11-25"));
}

TEST_CASE("dispatch_mcp_request: initialize echoes protocolVersion and advertises listChanged") {
    McpServerState state;
    json req = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params", {{"protocolVersion", "2025-03-26"}}}
    };

    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE_EQ(res["result"]["protocolVersion"].get<std::string>(), std::string("2025-03-26"));
    REQUIRE(res["result"]["capabilities"]["tools"]["listChanged"].get<bool>());
    REQUIRE(res["result"]["capabilities"]["resources"]["listChanged"].get<bool>());
    REQUIRE(res["result"]["capabilities"]["prompts"]["listChanged"].get<bool>());
}

TEST_CASE("dispatch_mcp_request: ping returns an empty result object") {
    McpServerState state;
    json req = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "ping"}};
    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE(res["result"].is_object());
    REQUIRE(res["result"].empty());
}

TEST_CASE("dispatch_mcp_request: unknown method returns -32601") {
    McpServerState state;
    json req = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "nonexistent/method"}};
    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE_EQ(res["error"]["code"].get<int>(), -32601);
}

TEST_CASE("dispatch_mcp_request: tools/list reflects registered tools") {
    McpServerState state;
    add_echo_tool(state);
    json req = {{"jsonrpc", "2.0"}, {"id", 4}, {"method", "tools/list"}};
    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE_EQ(res["result"]["tools"].size(), 1u);
    REQUIRE_EQ(res["result"]["tools"][0]["name"].get<std::string>(), std::string("echo"));
}

TEST_CASE("dispatch_mcp_request: tools/call invokes the handler and returns its result") {
    McpServerState state;
    add_echo_tool(state);
    json req = {
        {"jsonrpc", "2.0"},
        {"id", 5},
        {"method", "tools/call"},
        {"params", {{"name", "echo"}, {"arguments", {{"text", "hi there"}}}}}
    };
    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE_EQ(res["result"]["content"][0]["text"].get<std::string>(), std::string("hi there"));
}

TEST_CASE("dispatch_mcp_request: tools/call with unknown tool returns -32602") {
    McpServerState state;
    add_echo_tool(state);
    json req = {
        {"jsonrpc", "2.0"},
        {"id", 6},
        {"method", "tools/call"},
        {"params", {{"name", "does_not_exist"}}}
    };
    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE_EQ(res["error"]["code"].get<int>(), -32602);
}

TEST_CASE("dispatch_mcp_request: resources/read on unknown uri returns -32002") {
    McpServerState state;
    json req = {
        {"jsonrpc", "2.0"},
        {"id", 7},
        {"method", "resources/read"},
        {"params", {{"uri", "missing://nothing"}}}
    };
    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE_EQ(res["error"]["code"].get<int>(), -32002);
}

TEST_CASE("dispatch_mcp_request: prompts/get with missing required argument returns -32602") {
    McpServerState state;
    state.prompts.register_prompt({
        .name = "need_arg",
        .description = "desc",
        .arguments = { {.name = "required_field", .description = "desc", .required = true} },
        .handler = [](const PromptArgumentsMap& args, const ToolContext&) -> net::awaitable<PromptResult> {
            PromptResult result;
            result.messages.push_back(PromptMessage::user_text(args.at("required_field")));
            co_return result;
        }
    });

    json req = {
        {"jsonrpc", "2.0"},
        {"id", 8},
        {"method", "prompts/get"},
        {"params", {{"name", "need_arg"}, {"arguments", json::object()}}}
    };
    json res = run_awaitable(dispatch_mcp_request(req, state));
    REQUIRE_EQ(res["error"]["code"].get<int>(), -32602);
}

TEST_CASE("json_string_or never throws") {
    REQUIRE_EQ(json_string_or(json{{"m", "x"}}, "m"), std::string("x"));
    REQUIRE_EQ(json_string_or(json{{"m", 5}}, "m", "d"), std::string("d"));
    REQUIRE_EQ(json_string_or(json::array({1, 2}), "m", "d"), std::string("d"));
    REQUIRE_EQ(json_string_or(json(nullptr), "m"), std::string(""));
}

// initialize records the client's capabilities in the session store, the one
// place every transport's elicitation decision reads (session_can_elicit()).
TEST_CASE("dispatch_mcp_request: initialize records the client's capabilities for its session") {
    McpServerState state;
    const std::string session = state.sessions.create_session("2025-06-18", json::object());
    const json caps = {{"elicitation", json::object()}};
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                {"params", {{"protocolVersion", "2025-06-18"}, {"capabilities", caps}}}};
    run_awaitable(dispatch_mcp_request(req, state, nullptr, session));
    REQUIRE_EQ(state.sessions.client_capabilities(session), caps);

    // A later initialize on the same session replaces them.
    req["params"]["capabilities"] = json::object();
    run_awaitable(dispatch_mcp_request(req, state, nullptr, session));
    REQUIRE_EQ(state.sessions.client_capabilities(session), json::object());
}

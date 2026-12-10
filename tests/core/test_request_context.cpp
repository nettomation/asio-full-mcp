// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "protocol_version.hpp"
#include "request_context_parse.hpp"
#include "dispatcher.hpp"

// MCP 2026-07-28 per-request context (request_context.hpp) and what the
// dispatcher does with it: server/discover, UnsupportedProtocolVersionError,
// resultType/serverInfo in modern results, and unchanged legacy answers.

namespace {

template <typename T>
T run_rc(net::awaitable<T> aw) {
    net::io_context ioc;
    std::optional<T> result;
    net::co_spawn(ioc, std::move(aw), [&](std::exception_ptr ep, T value) {
        if (ep) std::rethrow_exception(ep);
        result = std::move(value);
    });
    ioc.run();
    return std::move(*result);
}

json modern_meta(json caps = json::object()) {
    return {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
            {"io.modelcontextprotocol/clientCapabilities", std::move(caps)},
            {"io.modelcontextprotocol/clientInfo", {{"name", "probe"}, {"version", "9"}}},
            {"io.modelcontextprotocol/logLevel", "info"}};
}

json request(const char* method, json params = json::object()) {
    return {{"jsonrpc", "2.0"}, {"id", 7}, {"method", method}, {"params", std::move(params)}};
}

// Registers a tool that returns what its ToolContext saw.
void add_context_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "whoami",
        .description = "Reports the request context",
        .input_schema = {{"type", "object"}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            const RequestContext& r = ctx.request();
            json seen = {{"version", r.protocol_version}, {"modern", r.modern},
                         {"caps", r.client_capabilities}, {"info", r.client_info},
                         {"log", r.log_level ? json(log_level_name(*r.log_level)) : json(nullptr)},
                         {"can_elicit", ctx.can_elicit()}};
            co_return ToolRegistry::make_text_result(seen.dump());
        }
    });
}

json seen_by_tool(const json& response) {
    return json::parse(response["result"]["content"][0]["text"].get<std::string>());
}

ToolContext::ElicitCallback dummy_elicit() {
    return [](std::string, json) -> net::awaitable<ElicitResult> { co_return ElicitResult{"accept"}; };
}

} // namespace

TEST_CASE("request context: legacy request reads the session's initialize") {
    McpServerState state;
    const std::string session = state.sessions.create_session("2025-03-26", json::object());
    const json caps = {{"elicitation", json::object()}};
    run_rc(dispatch_mcp_request(request("initialize", {{"protocolVersion", "2025-11-25"},
                                                       {"capabilities", caps},
                                                       {"clientInfo", {{"name", "c"}, {"version", "1"}}}}),
                                state, nullptr, session));
    auto parsed = parse_request_context(request("tools/list"), state.sessions, session);
    REQUIRE(std::holds_alternative<RequestContext>(parsed));
    const auto& ctx = std::get<RequestContext>(parsed);
    REQUIRE_FALSE(ctx.modern);
    REQUIRE_EQ(ctx.protocol_version, std::string("2025-11-25"));
    REQUIRE_EQ(ctx.client_capabilities, caps);
    REQUIRE_EQ(ctx.client_info["name"].get<std::string>(), std::string("c"));
    REQUIRE_FALSE(ctx.log_level.has_value());
    REQUIRE_EQ(ctx.session_id, session);

    // A legacy revision named in _meta is still served the legacy way.
    auto legacy_meta = parse_request_context(
        request("tools/list", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", "2025-11-25"}}}}),
        state.sessions, session);
    REQUIRE(std::holds_alternative<RequestContext>(legacy_meta));
    REQUIRE_FALSE(std::get<RequestContext>(legacy_meta).modern);
}

TEST_CASE("request context: 2026-07-28 request is built from _meta only") {
    McpServerState state;
    const std::string session = state.sessions.create_session("2025-11-25", json::object());
    state.sessions.record_initialize(session, "2025-11-25", json::object(), {{"elicitation", json::object()}});
    const json caps = {{"sampling", json::object()}};
    auto parsed = parse_request_context(request("tools/list", {{"_meta", modern_meta(caps)}}), state.sessions, session);
    REQUIRE(std::holds_alternative<RequestContext>(parsed));
    const auto& ctx = std::get<RequestContext>(parsed);
    REQUIRE(ctx.modern);
    REQUIRE_EQ(ctx.protocol_version, std::string("2026-07-28"));
    REQUIRE_EQ(ctx.client_capabilities, caps);  // not the session's elicitation
    REQUIRE_EQ(ctx.client_info["name"].get<std::string>(), std::string("probe"));
    REQUIRE(ctx.log_level == LogLevel::info);

    // Capabilities are required ({} = no optional ones); clientInfo is not.
    json bare = {{"_meta", {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}}}};
    auto parsed_bare = parse_request_context(request("tools/list", bare), state.sessions, "");
    REQUIRE(std::holds_alternative<InvalidRequestMeta>(parsed_bare));
    bare["_meta"]["io.modelcontextprotocol/clientCapabilities"] = json::object();
    auto parsed_empty = parse_request_context(request("tools/list", bare), state.sessions, "");
    REQUIRE_EQ(std::get<RequestContext>(parsed_empty).client_capabilities, json::object());
    REQUIRE(std::get<RequestContext>(parsed_empty).client_info.is_null());
}

TEST_CASE("dispatch: unsupported _meta protocolVersion gets UnsupportedProtocolVersionError") {
    McpServerState state;
    json res = run_rc(dispatch_mcp_request(
        request("tools/list", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", "1900-01-01"}}}}), state));
    const json expected = {
        {"jsonrpc", "2.0"}, {"id", 7},
        {"error", {{"code", -32022}, {"message", "Unsupported protocol version"},
                   {"data", {{"supported", json::array({"2026-07-28", "2025-11-25"})}, {"requested", "1900-01-01"}}}}}};
    REQUIRE_EQ(res, expected);

    // Not a string: still the version error, with the raw value as text.
    json res2 = run_rc(dispatch_mcp_request(
        request("tools/list", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", 5}}}}), state));
    REQUIRE_EQ(res2["error"]["code"].get<int>(), -32022);
    REQUIRE_EQ(res2["error"]["data"]["requested"].get<std::string>(), std::string("5"));
}

TEST_CASE("dispatch: server/discover lists both revisions and the server's identity") {
    McpServerState state;
    for (const json& params : {json{{"_meta", modern_meta()}}, json::object()}) {
        json res = run_rc(dispatch_mcp_request(request("server/discover", params), state));
        json r = res["result"];
        REQUIRE_EQ(r["supportedVersions"], json::array({"2026-07-28", "2025-11-25"}));
        // listChanged / subscribe: delivered on subscriptions/listen streams.
        const json caps = {{"tools", {{"listChanged", true}}},
                           {"resources", {{"listChanged", true}, {"subscribe", true}}},
                           {"prompts", {{"listChanged", true}}},
                           {"logging", json::object()}};
        REQUIRE_EQ(r["capabilities"], caps);
        REQUIRE_EQ(r["resultType"].get<std::string>(), std::string("complete"));
        REQUIRE_EQ(r["_meta"]["io.modelcontextprotocol/serverInfo"], state.server_info);
        REQUIRE_EQ(r["ttlMs"].get<int>(), 0);
        REQUIRE_EQ(r["cacheScope"].get<std::string>(), std::string("private"));
    }
}

TEST_CASE("dispatch: 2026-07-28 results carry serverInfo; legacy results are unchanged") {
    McpServerState state;
    json modern = run_rc(dispatch_mcp_request(request("tools/list", {{"_meta", modern_meta()}}), state));
    REQUIRE_EQ(modern["result"]["_meta"]["io.modelcontextprotocol/serverInfo"], state.server_info);
    REQUIRE_EQ(modern["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(modern["result"]["ttlMs"].get<int>(), 0);

    json legacy = run_rc(dispatch_mcp_request(request("tools/list"), state));
    const json expected = {{"jsonrpc", "2.0"}, {"id", 7}, {"result", {{"tools", json::array()}}}};
    REQUIRE_EQ(legacy, expected);

    // Errors stay plain JSON-RPC errors in both eras.
    json err = run_rc(dispatch_mcp_request(request("no/such", {{"_meta", modern_meta()}}), state));
    REQUIRE_EQ(err["error"]["code"].get<int>(), -32601);
    REQUIRE_FALSE(err.contains("result"));

    // Not cacheable: a tool call gets resultType + serverInfo but no ttlMs.
    // (ping is removed in 2026-07-28: Method not found.)
    json ping = run_rc(dispatch_mcp_request(request("ping", {{"_meta", modern_meta()}}), state));
    REQUIRE_EQ(ping["error"]["code"].get<int>(), -32601);
    add_context_tool(state);
    json called = run_rc(dispatch_mcp_request(request("tools/call", {{"name", "whoami"}, {"_meta", modern_meta()}}),
                                              state));
    REQUIRE_FALSE(called["result"].contains("ttlMs"));
    REQUIRE(called["result"]["_meta"].contains("io.modelcontextprotocol/serverInfo"));
}

TEST_CASE("dispatch: tools read the request context in both revisions") {
    McpServerState state;
    add_context_tool(state);
    const std::string session = state.sessions.create_session("2025-11-25", json::object());
    state.sessions.record_initialize(session, "2025-11-25", {{"name", "legacy"}, {"version", "1"}},
                                     {{"elicitation", json::object()}});

    json legacy = run_rc(dispatch_mcp_request(request("tools/call", {{"name", "whoami"}}), state, nullptr,
                                              session, "", dummy_elicit()));
    json seen = seen_by_tool(legacy);
    REQUIRE_EQ(seen["version"].get<std::string>(), std::string("2025-11-25"));
    REQUIRE_FALSE(seen["modern"].get<bool>());
    REQUIRE_EQ(seen["info"]["name"].get<std::string>(), std::string("legacy"));
    REQUIRE(seen["can_elicit"].get<bool>());
    REQUIRE_FALSE(legacy["result"].contains("resultType"));

    // Same session, modern request: _meta wins, no server-initiated elicitation.
    json modern = run_rc(dispatch_mcp_request(request("tools/call", {{"name", "whoami"}, {"_meta", modern_meta()}}),
                                              state, nullptr, session, "", dummy_elicit()));
    seen = seen_by_tool(modern);
    REQUIRE_EQ(seen["version"].get<std::string>(), std::string("2026-07-28"));
    REQUIRE(seen["modern"].get<bool>());
    REQUIRE_EQ(seen["info"]["name"].get<std::string>(), std::string("probe"));
    REQUIRE_EQ(seen["log"].get<std::string>(), std::string("info"));
    REQUIRE_FALSE(seen["can_elicit"].get<bool>());
    REQUIRE_EQ(modern["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(modern["result"]["_meta"]["io.modelcontextprotocol/serverInfo"], state.server_info);
}

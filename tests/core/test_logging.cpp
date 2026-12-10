// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "dispatcher.hpp"
#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "rpc_session.hpp"
#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"

#include <sstream>

// Logging utility (notifications/message) and the methods 2026-07-28
// removes:
//   - 2025-11-25: logging/setLevel sets the session's minimum level (bad
//     level -32602); a session that never sent it gets no log messages;
//   - 2026-07-28: only requests with _meta "io.modelcontextprotocol/logLevel"
//     get log messages, filtered by it, on their own response stream;
//     logging/setLevel, initialize and ping are Method not found (-32601,
//     HTTP 404);
//   - `logging` is advertised in initialize and server/discover.

using namespace asio_full_mcp::testing::oauth;

namespace {

const std::string kModern = "2026-07-28";

json modern_meta(std::optional<std::string> log_level = std::nullopt) {
    json m = {{"io.modelcontextprotocol/protocolVersion", kModern},
              {"io.modelcontextprotocol/clientCapabilities", json::object()}};
    if (log_level) m["io.modelcontextprotocol/logLevel"] = *log_level;
    return m;
}

json rpc(int id, const std::string& method, json params = json::object()) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

json call_logger(int id, std::optional<json> meta = std::nullopt) {
    json params = {{"name", "log_probe"}, {"arguments", json::object()}};
    if (meta) params["_meta"] = *meta;
    return rpc(id, "tools/call", std::move(params));
}

// Logs one message per level, debug ... emergency, with logger "probe".
void add_log_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "log_probe",
        .description = "Logs one message per level",
        .input_schema = {{"type", "object"}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            for (auto name : mcp_logging::kLevelNames) {
                co_await ctx.log(*parse_log_level(name), {{"said", std::string(name)}}, "probe");
            }
            co_return ToolRegistry::make_text_result("logged");
        }
    });
}

int code_of(const json& response) {
    json r = response;
    return r.contains("error") ? r["error"]["code"].get<int>() : 0;
}

// Dispatches `req`; log messages go to `logs` as the notifications the
// transports would send.
json run_logged(const McpServerState& state, const json& req, const std::string& session,
                std::vector<json>* logs = nullptr) {
    ToolContext::LogCallback log;
    if (logs) {
        log = [logs](LogLevel level, json data, std::string logger) -> net::awaitable<void> {
            logs->push_back(make_log_notification(level, std::move(data), logger));
            co_return;
        };
    }
    net::io_context ioc;
    json out;
    net::co_spawn(ioc, dispatch_mcp_request(req, state, nullptr, session, "", nullptr, std::move(log)),
                  [&](std::exception_ptr e, json r) { if (e) std::rethrow_exception(e); out = std::move(r); });
    ioc.run();
    return out;
}

std::vector<std::string> levels_of(const std::vector<json>& messages) {
    std::vector<std::string> out;
    for (const auto& m : messages) {
        if (json_string_or(m, "method") != "notifications/message") continue;
        json params = m["params"];
        out.push_back(params["level"].get<std::string>());
    }
    return out;
}

// Every `data:` payload of an SSE body, or the body itself if it is JSON.
std::vector<json> messages_of(const http::response<http::string_body>& res) {
    std::vector<json> out;
    if (header(res, "Content-Type").rfind("text/event-stream", 0) != 0) {
        out.push_back(json::parse(res.body()));
        return out;
    }
    std::istringstream lines(res.body());
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("data: ", 0) == 0) out.push_back(json::parse(line.substr(6)));
    }
    return out;
}

std::map<std::string, std::string> modern_headers(const json& body) {
    std::map<std::string, std::string> h = {{"Accept", "application/json, text/event-stream"},
                                            {"MCP-Protocol-Version", kModern},
                                            {"Mcp-Method", body.value("method", "")}};
    if (body.contains("params") && body["params"].contains("name")) h["Mcp-Name"] = body["params"]["name"].get<std::string>();
    return h;
}

const std::vector<std::string> kWarningAndUp = {"warning", "error", "critical", "alert", "emergency"};

} // namespace

TEST_CASE("logging: level names round-trip and order like RFC 5424") {
    for (auto name : mcp_logging::kLevelNames) {
        auto level = parse_log_level(name);
        REQUIRE(level.has_value());
        REQUIRE_EQ(log_level_name(*level), std::string(name));
    }
    REQUIRE(LogLevel::debug < LogLevel::info);
    REQUIRE(LogLevel::alert < LogLevel::emergency);
    REQUIRE_FALSE(parse_log_level("INFO").has_value());
    REQUIRE_FALSE(parse_log_level("").has_value());
    const json expected = {{"jsonrpc", "2.0"}, {"method", "notifications/message"},
                           {"params", {{"level", "error"}, {"logger", "db"}, {"data", "boom"}}}};
    REQUIRE_EQ(make_log_notification(LogLevel::error, "boom", "db"), expected);
    REQUIRE_FALSE(make_log_notification(LogLevel::info, "x", "")["params"].contains("logger"));
}

TEST_CASE("logging: 2025-11-25 session gets nothing until logging/setLevel, then that level and up") {
    McpServerState state;
    add_log_tool(state);
    const std::string session = state.sessions.create_session("2025-11-25", json::object());

    std::vector<json> logs;
    json r = run_logged(state, call_logger(1), session, &logs);
    REQUIRE(r.contains("result"));
    REQUIRE(logs.empty());

    json set = run_logged(state, rpc(2, "logging/setLevel", {{"level", "warning"}}), session);
    const json expected = {{"jsonrpc", "2.0"}, {"id", 2}, {"result", json::object()}};
    REQUIRE_EQ(set, expected);
    REQUIRE(state.sessions.log_level(session) == LogLevel::warning);
    run_logged(state, call_logger(3), session, &logs);
    REQUIRE(levels_of(logs) == kWarningAndUp);
    REQUIRE_EQ(logs[0]["params"]["logger"].get<std::string>(), std::string("probe"));
    REQUIRE_EQ(logs[0]["params"]["data"]["said"].get<std::string>(), std::string("warning"));

    // Another session is not affected.
    const std::string other = state.sessions.create_session("2025-11-25", json::object());
    logs.clear();
    run_logged(state, call_logger(4), other, &logs);
    REQUIRE(logs.empty());

    // Bad level: -32602, the session keeps its level.
    for (const json& params : {json{{"level", "verbose"}}, json{{"level", 3}}, json::object()}) {
        REQUIRE_EQ(code_of(run_logged(state, rpc(5, "logging/setLevel", params), session)), -32602);
    }
    REQUIRE_EQ(code_of(run_logged(state, {{"jsonrpc", "2.0"}, {"id", 6}, {"method", "logging/setLevel"}}, session)),
               -32602);
    REQUIRE(state.sessions.log_level(session) == LogLevel::warning);
}

TEST_CASE("logging: 2026-07-28 logs only with _meta logLevel, filtered by it") {
    McpServerState state;
    add_log_tool(state);
    // Even a session with a level does not leak into a modern request.
    const std::string session = state.sessions.create_session("2025-11-25", json::object());
    state.sessions.set_log_level(session, LogLevel::debug);

    std::vector<json> logs;
    json r = run_logged(state, call_logger(1, modern_meta()), session, &logs);
    REQUIRE_EQ(r["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE(logs.empty());

    run_logged(state, call_logger(2, modern_meta("warning")), "", &logs);
    REQUIRE(levels_of(logs) == kWarningAndUp);

    // Not a level name: malformed _meta (-32602), the tool does not run.
    logs.clear();
    for (const json& bad : {json("loud"), json(5)}) {
        json meta = modern_meta();
        meta["io.modelcontextprotocol/logLevel"] = bad;
        REQUIRE_EQ(code_of(run_logged(state, call_logger(3, meta), "", &logs)), -32602);
    }
    REQUIRE(logs.empty());
}

TEST_CASE("logging: 2026-07-28 removes initialize, ping and logging/setLevel; 2025 keeps them") {
    McpServerState state;
    const std::string session = state.sessions.create_session("2025-11-25", json::object());
    for (const char* method : {"initialize", "ping", "logging/setLevel"}) {
        json params = {{"_meta", modern_meta("info")}, {"level", "info"}, {"protocolVersion", "2025-11-25"}};
        json r = run_logged(state, rpc(9, method, params), session);
        REQUIRE_EQ(code_of(r), -32601);
        REQUIRE_EQ(r["id"].get<int>(), 9);
    }
    REQUIRE_FALSE(state.sessions.log_level(session).has_value());  // modern setLevel stored nothing

    REQUIRE(run_logged(state, rpc(1, "ping"), session)["result"].empty());
    REQUIRE(run_logged(state, rpc(2, "logging/setLevel", {{"level", "info"}}), session)["result"].empty());
    REQUIRE(run_logged(state, rpc(3, "initialize", {{"protocolVersion", "2025-11-25"}}), session)
                ["result"].contains("protocolVersion"));
}

TEST_CASE("logging: the capability is advertised in initialize and server/discover") {
    McpServerState state;
    json init = run_logged(state, rpc(1, "initialize", {{"protocolVersion", "2025-11-25"}}), "");
    REQUIRE_EQ(init["result"]["capabilities"]["logging"], json::object());
    json discover = run_logged(state, rpc(2, "server/discover", {{"_meta", modern_meta()}}), "");
    REQUIRE_EQ(discover["result"]["capabilities"]["logging"], json::object());
}

TEST_CASE("logging over the message transports: log messages come before the response") {
    McpServerState state;
    add_log_tool(state);
    const std::string session = state.sessions.create_session("2025-11-25", json::object());
    std::vector<json> sent;
    RpcSink sink = [&sent](json m) -> net::awaitable<void> { sent.push_back(std::move(m)); co_return; };
    auto run_text = [&](const json& msg) {
        net::io_context ioc;
        net::co_spawn(ioc, handle_rpc_text(msg.dump(), state, sink, session, ""), net::detached);
        ioc.run();
    };
    run_text(rpc(1, "logging/setLevel", {{"level", "critical"}}));
    run_text(call_logger(2));
    REQUIRE_EQ(sent.size(), std::size_t(5));  // setLevel result, 3 logs, call result
    const std::vector<std::string> expected = {"critical", "alert", "emergency"};
    REQUIRE(levels_of(sent) == expected);
    REQUIRE_EQ(sent.back()["id"].get<int>(), 2);
}

TEST_CASE("logging over HTTP: 2025 session after setLevel gets an event stream, otherwise plain JSON") {
    auto state = asio_full_mcp::testing::make_server();
    add_log_tool(*state);
    LoopbackServer server(state);
    json init = kInitialize;
    init["params"]["protocolVersion"] = "2025-11-25";
    const std::string session = header(server.post_mcp(init, ""), "Mcp-Session-Id");
    REQUIRE(!session.empty());

    auto plain = server.post_mcp(call_logger(2), "", session);
    REQUIRE_EQ(header(plain, "Content-Type"), std::string("application/json"));
    REQUIRE(levels_of(messages_of(plain)).empty());

    auto set = server.post_mcp(rpc(3, "logging/setLevel", {{"level", "error"}}), "", session);
    REQUIRE_EQ(json::parse(set.body())["result"], json::object());
    auto streamed = server.post_mcp(call_logger(4), "", session);
    REQUIRE_EQ(streamed.result(), http::status::ok);
    REQUIRE_EQ(header(streamed, "Content-Type").rfind("text/event-stream", 0), std::size_t(0));
    REQUIRE_EQ(header(streamed, "Mcp-Session-Id"), session);
    auto messages = messages_of(streamed);
    const std::vector<std::string> expected = {"error", "critical", "alert", "emergency"};
    REQUIRE(levels_of(messages) == expected);
    REQUIRE_EQ(messages.back()["id"].get<int>(), 4);
}

TEST_CASE("logging over HTTP: 2026-07-28 logs on the request's stream only with _meta logLevel") {
    auto state = asio_full_mcp::testing::make_server();
    add_log_tool(*state);
    LoopbackServer server(state);

    json quiet = call_logger(1, modern_meta());
    auto plain = server.request(http::verb::post, "/mcp", quiet.dump(), "application/json", modern_headers(quiet));
    REQUIRE_EQ(plain.result(), http::status::ok);
    REQUIRE_EQ(header(plain, "Content-Type"), std::string("application/json"));
    REQUIRE(levels_of(messages_of(plain)).empty());

    json loud = call_logger(2, modern_meta("alert"));
    auto streamed = server.request(http::verb::post, "/mcp", loud.dump(), "application/json", modern_headers(loud));
    REQUIRE_EQ(streamed.result(), http::status::ok);
    REQUIRE_EQ(header(streamed, "Content-Type").rfind("text/event-stream", 0), std::size_t(0));
    auto messages = messages_of(streamed);
    const std::vector<std::string> expected = {"alert", "emergency"};
    REQUIRE(levels_of(messages) == expected);
    REQUIRE_EQ(messages.back()["result"]["resultType"].get<std::string>(), std::string("complete"));

    // A logLevel request to an unknown tool stays a plain JSON error.
    json unknown = loud;
    unknown["params"]["name"] = "no_such_tool";
    auto missing = server.request(http::verb::post, "/mcp", unknown.dump(), "application/json",
                                  modern_headers(unknown));
    REQUIRE_EQ(header(missing, "Content-Type"), std::string("application/json"));

    // Removed methods: 404 + -32601, no session created.
    for (const char* method : {"initialize", "ping", "logging/setLevel"}) {
        json body = rpc(7, method, {{"_meta", modern_meta()}});
        auto res = server.request(http::verb::post, "/mcp", body.dump(), "application/json", modern_headers(body));
        REQUIRE_EQ(res.result(), http::status::not_found);
        REQUIRE_EQ(code_of(json::parse(res.body())), -32601);
    }
    REQUIRE_EQ(state->sessions.active_session_count(), std::size_t(0));
}

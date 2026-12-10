// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "dispatcher.hpp"
#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "rpc_session.hpp"
#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"

#include <sstream>

// Progress notifications (spec basic/utilities/progress, 2025-11-25 and
// 2026-07-28): sent only when the request carries params._meta.progressToken,
// carrying exactly that token (string or integer, same JSON type), with
// increasing values, on every transport. Without a token the tool still runs
// and answers normally.

using namespace asio_full_mcp::testing::oauth;

namespace {

const std::string kModern = "2026-07-28";

// A fast streaming tool: progress 1, 2 (and a repeated 2 that must be
// dropped), then a result. With `ask`, it then asks a question (MRTR under
// 2026-07-28) and reports 3 once answered.
void add_progress_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "progress_probe",
        .description = "Reports progress 1, 2 of 3",
        .input_schema = {{"type", "object"}, {"properties", {{"ask", {{"type", "boolean"}}}}}},
        .streams_progress = true,
        .handler = [](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
            co_await ctx.report_progress(1, 3, "one");
            co_await ctx.report_progress(2, 3, "two");
            co_await ctx.report_progress(2, 3, "two again");  // not increasing: dropped
            if (args.value("ask", false)) {
                ElicitResult answer = co_await ctx.elicit(
                    "Continue?", {{"type", "object"}, {"properties", {{"ok", {{"type", "boolean"}}}}}});
                if (!answer.accepted()) co_return ToolRegistry::make_text_result("not confirmed");
                co_await ctx.report_progress(3, 3, "three");
            }
            co_return ToolRegistry::make_text_result("probe done");
        }
    });
}

json call_probe(const json& id, std::optional<json> token, bool ask = false) {
    json params = {{"name", "progress_probe"}, {"arguments", {{"ask", ask}}}};
    if (token) params["_meta"]["progressToken"] = *token;
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"}, {"params", std::move(params)}};
}

std::vector<json> progress_of(const std::vector<json>& messages) {
    std::vector<json> out;
    for (const auto& m : messages) {
        if (json_string_or(m, "method") == "notifications/progress") out.push_back(m);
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

// Checks the progress messages: tokens equal `token` with the same JSON
// type, progress values exactly `values`.
void require_progress(const std::vector<json>& messages, const json& token, const std::vector<double>& values) {
    const auto progress = progress_of(messages);
    REQUIRE_EQ(progress.size(), values.size());
    for (std::size_t i = 0; i < progress.size(); ++i) {
        json params = progress[i]["params"];
        REQUIRE(params["progressToken"] == token);
        REQUIRE_EQ(params["progressToken"].type_name(), std::string(token.type_name()));
        REQUIRE_EQ(params["progress"].get<double>(), values[i]);
    }
}

json result_of(const std::vector<json>& messages) {
    for (const auto& m : messages) {
        if (m.contains("result")) return m["result"];
    }
    return nullptr;
}

std::vector<json> run_rpc_text(const McpServerState& state, const json& request) {
    net::io_context ioc;
    std::vector<json> sent;
    RpcSink sink = [&sent](json m) -> net::awaitable<void> { sent.push_back(std::move(m)); co_return; };
    net::co_spawn(ioc, handle_rpc_text(request.dump(), state, sink, "sess-1", ""), net::detached);
    ioc.run();
    return sent;
}

json modern(json request, json capabilities = json::object()) {
    request["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"] = kModern;
    request["params"]["_meta"]["io.modelcontextprotocol/clientCapabilities"] = std::move(capabilities);
    return request;
}

std::map<std::string, std::string> modern_headers(const json& body) {
    return {{"Accept", "application/json, text/event-stream"}, {"MCP-Protocol-Version", kModern},
            {"Mcp-Method", body.value("method", "")}, {"Mcp-Name", body["params"].value("name", "")}};
}

std::shared_ptr<McpServerState> probe_server() {
    auto state = asio_full_mcp::testing::make_server();
    add_progress_tool(*state);
    return state;
}

} // namespace

// ---------------------------------------------------------------------------
// The token rule (shared by every transport)
// ---------------------------------------------------------------------------

#ifndef PROGRESS_RED_RUN
TEST_CASE("Progress: progress_token_of reads params._meta.progressToken with its JSON type") {
    auto with_meta = [](json meta) {
        return json{{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/call"}, {"params", {{"_meta", meta}}}};
    };
    auto s = progress_token_of(with_meta({{"progressToken", "abc"}}));
    REQUIRE(s.has_value());
    REQUIRE(s->is_string());
    REQUIRE_EQ(s->get<std::string>(), std::string("abc"));
    auto i = progress_token_of(with_meta({{"progressToken", -7}}));
    REQUIRE(i.has_value());
    REQUIRE(i->is_number_integer());
    REQUIRE_EQ(i->get<long long>(), -7LL);
    auto u = progress_token_of(with_meta({{"progressToken", 18446744073709551615ULL}}));
    REQUIRE(u.has_value());
    REQUIRE(u->is_number_unsigned());

    // No token, or not a string/integer: no progress (the request id is never used).
    REQUIRE_FALSE(progress_token_of(with_meta(json::object())).has_value());
    REQUIRE_FALSE(progress_token_of(with_meta({{"progressToken", 1.5}})).has_value());
    REQUIRE_FALSE(progress_token_of(with_meta({{"progressToken", nullptr}})).has_value());
    REQUIRE_FALSE(progress_token_of(with_meta({{"progressToken", json::object()}})).has_value());
    REQUIRE_FALSE(progress_token_of(with_meta({{"progressToken", true}})).has_value());
    REQUIRE_FALSE(progress_token_of(with_meta("not-an-object")).has_value());
    REQUIRE_FALSE(progress_token_of({{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/call"}}).has_value());
    REQUIRE_FALSE(progress_token_of({{"jsonrpc", "2.0"}, {"id", 9}, {"params", "x"}}).has_value());
}
#endif

TEST_CASE("Progress: make_progress_callback is empty without a token and drops non-increasing values") {
    std::vector<json> sent;
    RpcSink sink = [&sent](json m) -> net::awaitable<void> { sent.push_back(std::move(m)); co_return; };
    REQUIRE(!make_progress_callback(json{{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"},
                                         {"params", {{"name", "x"}}}},
                                    sink));

    auto cb = make_progress_callback(call_probe(3, json("tok")), sink);
    REQUIRE(static_cast<bool>(cb));
    net::io_context ioc;
    net::co_spawn(ioc, [&]() -> net::awaitable<void> {
        for (double p : {0.0, 0.0, 5.0, 4.0, 5.0, 6.5}) co_await cb(p, 10, "m");
    }, net::detached);
    ioc.run();
    require_progress(sent, "tok", {0.0, 5.0, 6.5});
}

// ---------------------------------------------------------------------------
// Message transports (WebSocket and stdio share handle_rpc_text)
// ---------------------------------------------------------------------------

TEST_CASE("Progress/messages: a string token is echoed, not the request id") {
    auto state = probe_server();
    auto sent = run_rpc_text(*state, call_probe("req-1", json("tok-a")));
    require_progress(sent, "tok-a", {1, 2});
    REQUIRE_EQ(sent.back()["id"].get<std::string>(), std::string("req-1"));
    REQUIRE_EQ(sent.back()["result"]["content"][0]["text"].get<std::string>(), std::string("probe done"));
}

TEST_CASE("Progress/messages: an integer token stays an integer") {
    auto state = probe_server();
    auto sent = run_rpc_text(*state, call_probe("req-2", json(42)));
    require_progress(sent, 42, {1, 2});
    sent = run_rpc_text(*state, call_probe(5, json("5")));  // string "5", integer id 5
    require_progress(sent, "5", {1, 2});
}

TEST_CASE("Progress/messages: no token, no progress; the tool still answers") {
    auto state = probe_server();
    auto sent = run_rpc_text(*state, call_probe(7, std::nullopt));
    REQUIRE_EQ(sent.size(), 1u);
    REQUIRE_EQ(sent[0]["id"].get<int>(), 7);
    REQUIRE_EQ(sent[0]["result"]["content"][0]["text"].get<std::string>(), std::string("probe done"));
}

TEST_CASE("Progress/messages: a 2026-07-28 request uses its _meta token too") {
    auto state = probe_server();
    auto sent = run_rpc_text(*state, modern(call_probe(8, json("m-1"))));
    require_progress(sent, "m-1", {1, 2});
    sent = run_rpc_text(*state, modern(call_probe(9, std::nullopt)));
    REQUIRE_EQ(sent.size(), 1u);
    REQUIRE(sent[0].contains("result"));
}

// ---------------------------------------------------------------------------
// HTTP, 2025-11-25 session flow
// ---------------------------------------------------------------------------

TEST_CASE("Progress/HTTP session: token string or integer -> SSE with that token; none -> plain JSON") {
    LoopbackServer server(probe_server());
    auto init = server.post_mcp(kInitialize, "");
    REQUIRE_EQ(init.result(), http::status::ok);
    const std::string session = header(init, "Mcp-Session-Id");
    REQUIRE(!session.empty());

    auto res = server.post_mcp(call_probe(2, json("s-tok")), "", session);
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Content-Type").rfind("text/event-stream", 0), std::size_t(0));
    auto messages = messages_of(res);
    require_progress(messages, "s-tok", {1, 2});
    REQUIRE_EQ(messages.back()["id"].get<int>(), 2);

    res = server.post_mcp(call_probe(3, json(3003)), "", session);
    require_progress(messages_of(res), 3003, {1, 2});

    res = server.post_mcp(call_probe(4, std::nullopt), "", session);
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Content-Type"), std::string("application/json"));
    REQUIRE_EQ(header(res, "Mcp-Session-Id"), session);
    messages = messages_of(res);
    REQUIRE_EQ(messages.size(), 1u);
    REQUIRE_EQ(result_of(messages)["content"][0]["text"].get<std::string>(), std::string("probe done"));
}

// ---------------------------------------------------------------------------
// HTTP, 2026-07-28 (no session)
// ---------------------------------------------------------------------------

TEST_CASE("Progress/HTTP sessionless: token on the request's own stream; none -> plain JSON") {
    LoopbackServer server(probe_server());
    json call = modern(call_probe(2, json("x-1")));
    auto res = server.request(http::verb::post, "/mcp", call.dump(), "application/json", modern_headers(call));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Content-Type").rfind("text/event-stream", 0), std::size_t(0));
    auto messages = messages_of(res);
    require_progress(messages, "x-1", {1, 2});
    REQUIRE_EQ(result_of(messages)["resultType"].get<std::string>(), std::string("complete"));

    call = modern(call_probe(3, json(0)));  // 0 is a valid integer token
    res = server.request(http::verb::post, "/mcp", call.dump(), "application/json", modern_headers(call));
    require_progress(messages_of(res), json(0), {1, 2});

    call = modern(call_probe(4, std::nullopt));
    res = server.request(http::verb::post, "/mcp", call.dump(), "application/json", modern_headers(call));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Content-Type"), std::string("application/json"));
    messages = messages_of(res);
    REQUIRE_EQ(messages.size(), 1u);
    REQUIRE_EQ(result_of(messages)["content"][0]["text"].get<std::string>(), std::string("probe done"));
}

// MRTR: the retry is a new request with its own _meta; its progress uses the
// retry's token, never the first round's.
TEST_CASE("Progress/HTTP sessionless: an MRTR retry reports with the retry's own token") {
    LoopbackServer server(probe_server());
    const json caps = {{"elicitation", {{"form", json::object()}}}};
    json call = modern(call_probe(1, json("round-1"), true), caps);
    auto res = server.request(http::verb::post, "/mcp", call.dump(), "application/json", modern_headers(call));
    auto messages = messages_of(res);
    require_progress(messages, "round-1", {1, 2});
    json first = result_of(messages);
    REQUIRE_EQ(first["resultType"].get<std::string>(), std::string("input_required"));
    const std::string key = first["inputRequests"].begin().key();

    json retry = modern(call_probe(2, json(77), true), caps);
    retry["params"]["inputResponses"] = {{key, {{"action", "accept"}, {"content", {{"ok", true}}}}}};
    retry["params"]["requestState"] = first["requestState"];
    res = server.request(http::verb::post, "/mcp", retry.dump(), "application/json", modern_headers(retry));
    messages = messages_of(res);
    require_progress(messages, 77, {1, 2, 3});
    REQUIRE_EQ(result_of(messages)["content"][0]["text"].get<std::string>(), std::string("probe done"));

    // A retry without a token gets no progress, just the result.
    json quiet = modern(call_probe(3, std::nullopt, true), caps);
    quiet["params"]["inputResponses"] = retry["params"]["inputResponses"];
    quiet["params"]["requestState"] = first["requestState"];
    res = server.request(http::verb::post, "/mcp", quiet.dump(), "application/json", modern_headers(quiet));
    REQUIRE_EQ(header(res, "Content-Type"), std::string("application/json"));
    messages = messages_of(res);
    REQUIRE_EQ(messages.size(), 1u);
    REQUIRE_EQ(result_of(messages)["content"][0]["text"].get<std::string>(), std::string("probe done"));
}

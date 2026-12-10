// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "rpc_session.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"

#include <boost/beast/websocket.hpp>
#include <deque>
#include <type_traits>

// Tests for the transport-neutral JSON-RPC message handling (rpc_session.hpp)
// used by the WebSocket and stdio transports.

namespace {

// Runs `handle_rpc_text` on its own io_context and returns everything the
// sink received.
std::vector<json> run_rpc_text(const McpServerState& state, const std::string& text) {
    net::io_context ioc;
    std::vector<json> sent;
    RpcSink sink = [&sent](json m) -> net::awaitable<void> { sent.push_back(std::move(m)); co_return; };
    net::co_spawn(ioc, handle_rpc_text(text, state, sink, "sess-1", ""), net::detached);
    ioc.run();
    return sent;
}

} // namespace

// Regression: handle_rpc_text is a coroutine. With reference / string_view
// parameters the frame stored only references, so a caller passing
// temporaries (run_rpc_text above passes "sess-1" and "") left it reading
// destroyed strings when the coroutine first ran inside ioc.run()
// (stack-use-after-scope under ASan, intermittent SIGSEGV in release). Every
// argument that is not long-lived shared state must be taken by value.
TEST_CASE("RpcSession: handle_rpc_text owns its arguments (no dangling references)") {
    // The SessionScope is long-lived (it outlives every handler of its loop).
    using Expected = net::awaitable<void> (*)(std::string, const McpServerState&, RpcSink, std::string,
                                              std::string, SessionScope*);
    const bool by_value = std::is_same_v<decltype(&handle_rpc_text), Expected>;
    REQUIRE(by_value);
}

TEST_CASE("RpcSession: run_message_loop owns its arguments (no dangling references)") {
    using Expected = net::awaitable<void> (*)(SessionScope&, const McpServerState&, MessageReader, RpcSink,
                                              std::string, std::string);
    const bool by_value = std::is_same_v<decltype(&run_message_loop), Expected>;
    REQUIRE(by_value);
}

TEST_CASE("RpcSession: temporaries passed to handle_rpc_text outlive the call") {
    auto state = build_default_server(1, false, true);
    net::io_context ioc;
    std::vector<json> sent;
    RpcSink sink = [&sent](json m) -> net::awaitable<void> { sent.push_back(std::move(m)); co_return; };
    // Long (heap-allocated) temporaries, destroyed before ioc.run() starts the coroutine.
    net::co_spawn(ioc,
                  handle_rpc_text(std::string(R"({"jsonrpc":"2.0","id":7,"method":"ping"})"), *state, sink,
                                  std::string(64, 's'), std::string(64, 't')),
                  net::detached);
    std::string scribble(64, 'x');  // likely reuses the freed buffers
    ioc.run();
    REQUIRE_EQ(sent.size(), 1u);
    REQUIRE_EQ(sent[0]["id"].get<int>(), 7);
}

TEST_CASE("RpcSession: malformed JSON gets a -32700 parse error") {
    auto state = build_default_server(1, false, true);
    auto sent = run_rpc_text(*state, "{not json");
    REQUIRE_EQ(sent.size(), 1u);
    REQUIRE_EQ(sent[0]["error"]["code"].get<int>(), -32700);
}

TEST_CASE("RpcSession: notifications are dispatched but get no response") {
    auto state = build_default_server(1, false, true);
    auto sent = run_rpc_text(*state, R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    REQUIRE(sent.empty());
}

TEST_CASE("RpcSession: requests get exactly one response with their id") {
    auto state = build_default_server(1, false, true);
    auto sent = run_rpc_text(*state, R"({"jsonrpc":"2.0","id":7,"method":"tools/list"})");
    REQUIRE_EQ(sent.size(), 1u);
    REQUIRE_EQ(sent[0]["id"].get<int>(), 7);
    REQUIRE(sent[0]["result"]["tools"].is_array());
}

TEST_CASE("RpcSession: streaming tool sends progress notifications before the result") {
    auto state = build_default_server(1, false, true);
    auto sent = run_rpc_text(*state,
        R"({"jsonrpc":"2.0","id":"p1","method":"tools/call","params":{"name":"slow_countdown","arguments":{"steps":2,"delay_ms":1},"_meta":{"progressToken":"t1"}}})");
    REQUIRE(sent.size() >= 2u);
    REQUIRE_EQ(sent.front()["method"].get<std::string>(), std::string("notifications/progress"));
    REQUIRE_EQ(sent.front()["params"]["progressToken"].get<std::string>(), std::string("t1"));  // not the id
    REQUIRE_EQ(sent.back()["id"].get<std::string>(), std::string("p1"));
    REQUIRE(sent.back().contains("result"));
}

TEST_CASE("RpcSession: bearer_token_from reads only Bearer credentials") {
    http::request<http::string_body> req{http::verb::post, "/mcp", 11};
    REQUIRE_EQ(bearer_token_from(req), std::string(""));
    req.set(http::field::authorization, "Basic abc");
    REQUIRE_EQ(bearer_token_from(req), std::string(""));
    req.set(http::field::authorization, "Bearer tok123");
    REQUIRE_EQ(bearer_token_from(req), std::string("tok123"));
}

TEST_CASE("RpcSession: is_benign_disconnect covers ordinary disconnects only") {
    REQUIRE(is_benign_disconnect(net::error::eof));
    REQUIRE(is_benign_disconnect(net::error::operation_aborted));
    REQUIRE(is_benign_disconnect(net::error::connection_reset));
    REQUIRE(is_benign_disconnect(net::error::broken_pipe));
    REQUIRE(is_benign_disconnect(http::error::end_of_stream));
    REQUIRE(is_benign_disconnect(beast::websocket::error::closed));
    REQUIRE(is_benign_disconnect(beast::error::timeout));
    REQUIRE(is_benign_disconnect(ssl::error::stream_truncated));
    REQUIRE_FALSE(is_benign_disconnect(net::error::access_denied));
    REQUIRE_FALSE(is_benign_disconnect(http::error::bad_target));
}

namespace {

// Feeds `lines` to run_message_loop(), then ends the input (EOF) once
// `end_when(sent)` holds. Returns what the sink got and how many messages
// had been sent when the loop returned.
struct LoopRun {
    std::vector<json> sent;
    std::size_t sent_when_loop_returned = 0;
};

LoopRun run_loop(McpServerState& state, const std::string& session_id, std::deque<std::string> lines,
                 std::function<bool(const std::vector<json>&)> end_when = nullptr) {
    net::io_context ioc;
    LoopRun run;
    RpcSink sink = make_serialized_sink(ioc.get_executor(), [&run](std::string text) -> net::awaitable<void> {
        run.sent.push_back(json::parse(text));
        co_return;
    });
    MessageReader read = [&]() -> net::awaitable<std::string> {
        if (!lines.empty()) {
            std::string line = std::move(lines.front());
            lines.pop_front();
            co_return line;
        }
        net::steady_timer t(co_await net::this_coro::executor);
        while (end_when && !end_when(run.sent)) {
            t.expires_after(std::chrono::milliseconds(5));
            co_await t.async_wait(net::use_awaitable);
        }
        throw boost::system::system_error(net::error::eof);
    };
    auto scope = std::make_shared<SessionScope>(state, session_id, nullptr);
    net::co_spawn(ioc, run_message_loop(*scope, state, read, sink, "", "test"),
                  [&](std::exception_ptr) { run.sent_when_loop_returned = run.sent.size(); scope.reset(); });
    ioc.run();
    return run;
}

std::size_t index_of_response(const std::vector<json>& sent, const json& id) {
    for (std::size_t i = 0; i < sent.size(); ++i) {
        if (sent[i].contains("id") && sent[i]["id"] == id && !sent[i].contains("method")) return i;
    }
    return sent.size();
}

} // namespace

TEST_CASE("RpcSession: run_message_loop answers concurrently and drains before returning") {
    auto state = asio_full_mcp::testing::make_server();
    const std::string session = state->sessions.create_session("2025-06-18", json::object());
    auto run = run_loop(*state, session, {
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"slow_countdown","arguments":{"steps":1},"_meta":{"progressToken":1}}})",
        R"({"jsonrpc":"2.0","id":2,"method":"ping"})",
        "{not json"});
    // EOF came right after the three lines; the slow call still answered,
    // and before the loop returned (no handler outlives it).
    REQUIRE(index_of_response(run.sent, 1) < run.sent.size());
    REQUIRE(index_of_response(run.sent, 2) < index_of_response(run.sent, 1));  // ping didn't wait
    REQUIRE_EQ(run.sent_when_loop_returned, run.sent.size());
    REQUIRE_EQ(run.sent.size(), std::size_t(4));  // parse error, ping, progress, result
    REQUIRE_EQ(state->sessions.active_session_count(), std::size_t(0));  // scope ended the session
    REQUIRE_EQ(state->notifications.subscriber_count(), std::size_t(0));
}

TEST_CASE("RpcSession: run_message_loop elicits when initialize declared it, and end of input cancels") {
    auto state = asio_full_mcp::testing::make_server();
    const std::string session = state->sessions.create_session("2025-06-18", json::object());
    auto asked = [](const std::vector<json>& sent) {
        for (const auto& m : sent) if (m.value("method", "") == "elicitation/create") return true;
        return false;
    };
    auto run = run_loop(*state, session, {
        R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"capabilities":{"elicitation":{}}}})",
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"greet_me","arguments":{}}})"},
        asked);
    REQUIRE(asked(run.sent));
    const std::size_t result = index_of_response(run.sent, 1);
    REQUIRE(result < run.sent.size());
    REQUIRE_EQ(run.sent[result]["result"]["content"][0]["text"].get<std::string>(),
               std::string("The user did not answer (cancel)."));
    REQUIRE_EQ(run.sent_when_loop_returned, run.sent.size());
    REQUIRE_EQ(state->client_requests.size(), std::size_t(0));
}

TEST_CASE("RpcSession: SessionScope tears down subscription, registration and session") {
    McpServerState state;
    net::io_context ioc;
    const std::string session = state.sessions.create_session("2025-06-18", json::object());
    bool closed = false;
    {
        SessionScope scope(state, session, [&] { closed = true; });
        auto channel = scope.subscribe_notifications(ioc.get_executor());
        auto ticket = state.client_requests.open(session, ioc.get_executor());
        REQUIRE_EQ(state.shutdown.active_count(), std::size_t(1));
        REQUIRE_EQ(state.notifications.subscriber_count(), std::size_t(1));
        REQUIRE_EQ(state.client_requests.size(), std::size_t(1));
    }
    REQUIRE_FALSE(closed);  // unregistered, not called
    REQUIRE_EQ(state.shutdown.active_count(), std::size_t(0));
    REQUIRE_EQ(state.notifications.subscriber_count(), std::size_t(0));
    REQUIRE_EQ(state.client_requests.size(), std::size_t(0));
    REQUIRE_EQ(state.sessions.active_session_count(), std::size_t(0));

    // A borrowed session ("") survives the scope.
    const std::string kept = state.sessions.create_session("2025-06-18", json::object());
    { SessionScope borrowed(state, "", nullptr); }
    REQUIRE(state.sessions.validate_and_touch(kept));
}

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "transport/http_transport.hpp"
#include "dispatcher.hpp"

#include <boost/beast/websocket.hpp>
#include <thread>

// WebSocket transport end to end: a real server on a loopback port, a
// WebSocket client upgrading /mcp.

namespace {

struct WsTestServer {
    std::shared_ptr<McpServerState> state = asio_full_mcp::testing::make_server();
    net::io_context ioc{1};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::thread thread;

    WsTestServer() {
        net::co_spawn(ioc, listen_loop(acceptor, *state, nullptr), net::detached);
        thread = std::thread([this] { ioc.run(); });
    }
    ~WsTestServer() {
        state->shutdown.initiate_shutdown();
        state->notifications.close_all();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }
    unsigned short port() const { return acceptor.local_endpoint().port(); }
};

bool wait_for(const std::function<bool()>& pred) {
    for (int i = 0; i < 200; ++i) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

} // namespace

TEST_CASE("Integration/WebSocket: tools/list works and the connection is one MCP session") {
    WsTestServer server;
    {
        net::io_context cioc;
        beast::websocket::stream<beast::tcp_stream> ws(cioc);
        beast::get_lowest_layer(ws).connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), server.port()});
        ws.handshake("127.0.0.1", "/mcp");
        REQUIRE(wait_for([&] { return server.state->sessions.active_session_count() == 1; }));

        ws.text(true);
        ws.write(net::buffer(std::string(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")));
        beast::flat_buffer buf;
        ws.read(buf);
        json res = json::parse(beast::buffers_to_string(buf.data()));
        REQUIRE_EQ(res["id"].get<int>(), 1);
        REQUIRE(res["result"]["tools"].is_array());

        ws.close(beast::websocket::close_code::normal);
    }
    // Closing the WebSocket releases its session slot.
    REQUIRE(wait_for([&] { return server.state->sessions.active_session_count() == 0; }));
}

// Regression: after the upgrade the HTTP layer used to touch the moved-from
// stream (deadline/TLS shutdown, and its shutdown callback while the
// WebSocket was open) -> segfault.
TEST_CASE("Integration/WebSocket: abrupt disconnect after upgrade, then shutdown with a socket open") {
    WsTestServer server;
    net::io_context cioc;
    for (int i = 0; i < 3; ++i) {  // upgrade, then drop TCP without a close frame
        beast::websocket::stream<beast::tcp_stream> ws(cioc);
        beast::get_lowest_layer(ws).connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), server.port()});
        ws.handshake("127.0.0.1", "/mcp");
        beast::get_lowest_layer(ws).socket().close();
    }
    REQUIRE(wait_for([&] { return server.state->sessions.active_session_count() == 0; }));

    // Leave one open: WsTestServer's destructor runs force_close_remaining().
    beast::websocket::stream<beast::tcp_stream> open_ws(cioc);
    beast::get_lowest_layer(open_ws).connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), server.port()});
    open_ws.handshake("127.0.0.1", "/mcp");
    REQUIRE(wait_for([&] { return server.state->sessions.active_session_count() == 1; }));
    // The session id exists before the WebSocket registers for shutdown, so wait.
    REQUIRE(wait_for([&] { return server.state->shutdown.active_count() == 1; }));  // WS only, not HTTP too
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    REQUIRE_EQ(server.state->shutdown.active_count(), 1u);
}

namespace {

using WsClient = beast::websocket::stream<beast::tcp_stream>;

void connect_ws(WsClient& ws, unsigned short port) {
    beast::get_lowest_layer(ws).connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), port});
    ws.handshake("127.0.0.1", "/mcp");
    ws.text(true);
}

void send_ws(WsClient& ws, const json& message) {
    ws.write(net::buffer(message.dump()));
}

json read_ws(WsClient& ws) {
    beast::flat_buffer buf;
    ws.read(buf);
    return json::parse(beast::buffers_to_string(buf.data()));
}

// Reads frames until the response with `id` arrives; skips notifications.
json read_ws_response(WsClient& ws, const json& id) {
    for (;;) {
        json m = read_ws(ws);
        if (m.contains("id") && m["id"] == id && !m.contains("method")) return m;
    }
}

void initialize_ws(WsClient& ws, const json& capabilities) {
    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", "init"}, {"method", "initialize"},
                 {"params", {{"protocolVersion", "2025-06-18"}, {"capabilities", capabilities},
                             {"clientInfo", {{"name", "ws-test"}, {"version", "1"}}}}}});
    read_ws_response(ws, "init");
}

json greet_me_call(int id) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
            {"params", {{"name", "greet_me"}, {"arguments", json::object()}}}};
}

} // namespace

// Regression: frames used to be handled one at a time without an elicit
// callback, so greet_me answered "can't ask" at once over WebSocket.
TEST_CASE("Integration/WebSocket elicitation: the tool asks, the client answers on the same socket") {
    WsTestServer server;
    net::io_context cioc;
    WsClient ws(cioc);
    connect_ws(ws, server.port());
    initialize_ws(ws, {{"elicitation", json::object()}});

    send_ws(ws, greet_me_call(1));
    json question = read_ws(ws);
    REQUIRE_EQ(json_string_or(question, "method"), std::string("elicitation/create"));
    REQUIRE(question["id"].is_string());

    // A ping while the tool waits is answered at once.
    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "ping"}});
    REQUIRE(read_ws_response(ws, 2).contains("result"));

    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", question["id"]},
                 {"result", {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}});
    json result = read_ws_response(ws, 1);
    REQUIRE_EQ(result["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, Ada!"));
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(0));
    ws.close(beast::websocket::close_code::normal);
}

TEST_CASE("Integration/WebSocket elicitation: clients without the capability are not asked") {
    WsTestServer server;
    net::io_context cioc;
    WsClient ws(cioc);
    connect_ws(ws, server.port());
    initialize_ws(ws, json::object());
    send_ws(ws, greet_me_call(1));
    json result = read_ws(ws);
    REQUIRE_EQ(result["id"].get<int>(), 1);
    REQUIRE(result["result"]["isError"].get<bool>());
    ws.close(beast::websocket::close_code::normal);
}

// Closing the socket while a tool waits for the answer ends the question
// as "cancel" and the session goes away (nothing left waiting 10 minutes).
TEST_CASE("Integration/WebSocket elicitation: closing the connection cancels the open question") {
    WsTestServer server;
    net::io_context cioc;
    {
        WsClient ws(cioc);
        connect_ws(ws, server.port());
        initialize_ws(ws, {{"elicitation", json::object()}});
        send_ws(ws, greet_me_call(1));
        REQUIRE_EQ(json_string_or(read_ws(ws), "method"), std::string("elicitation/create"));
        REQUIRE_EQ(server.state->client_requests.size(), std::size_t(1));
        beast::get_lowest_layer(ws).socket().close();
    }
    REQUIRE(wait_for([&] { return server.state->client_requests.size() == 0; }));
    REQUIRE(wait_for([&] { return server.state->sessions.active_session_count() == 0; }));
    REQUIRE(wait_for([&] { return server.state->shutdown.active_count() == 0; }));
}

// Regression: each frame's handler was awaited before the next read, so a
// slow tool held back a ping sent after it until the tool had finished.
TEST_CASE("Integration/WebSocket: a slow tool does not block a ping or a second request") {
    WsTestServer server;
    net::io_context cioc;
    WsClient ws(cioc);
    connect_ws(ws, server.port());

    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                 {"params", {{"name", "slow_countdown"}, {"arguments", {{"steps", 2}}}}}});
    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "ping"}});
    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/list"}});

    const auto start = std::chrono::steady_clock::now();
    std::vector<json> order;  // ids of responses in arrival order
    while (order.size() < 3) {
        json m = read_ws(ws);
        if (m.contains("id") && !m.contains("method")) order.push_back(m["id"]);
    }
    REQUIRE_EQ(order.back().get<int>(), 1);  // the slow tool answers last
    REQUIRE(std::chrono::steady_clock::now() - start >= std::chrono::seconds(1));
    ws.close(beast::websocket::close_code::normal);
}

// Many concurrent writers (progress of several tool calls plus responses)
// on one socket: every frame arrives intact.
TEST_CASE("Integration/WebSocket: concurrent calls write whole frames") {
    WsTestServer server;
    net::io_context cioc;
    WsClient ws(cioc);
    connect_ws(ws, server.port());
    for (int i = 1; i <= 4; ++i) {
        send_ws(ws, {{"jsonrpc", "2.0"}, {"id", i}, {"method", "tools/call"},
                     {"params", {{"name", "slow_countdown"}, {"arguments", {{"steps", 1}}},
                                 {"_meta", {{"progressToken", i}}}}}});
    }
    for (int i = 10; i < 40; ++i) send_ws(ws, {{"jsonrpc", "2.0"}, {"id", i}, {"method", "ping"}});
    int responses = 0, progress = 0;
    while (responses < 34) {
        json m = read_ws(ws);  // throws on a broken frame
        if (json_string_or(m, "method") == "notifications/progress") {
            ++progress;
            REQUIRE(m["params"]["progressToken"].is_number_integer());  // the integer token sent
        } else if (m.contains("id")) {
            ++responses;
        }
    }
    REQUIRE_EQ(progress, 4);
    ws.close(beast::websocket::close_code::normal);
}

// Progress over a real WebSocket: only for the call that sent a
// _meta.progressToken, carrying that token with its JSON type (string here,
// integer in the test above), never the request id.
TEST_CASE("Integration/WebSocket: progress uses the request's progressToken, none without one") {
    WsTestServer server;
    net::io_context cioc;
    WsClient ws(cioc);
    connect_ws(ws, server.port());
    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                 {"params", {{"name", "slow_countdown"}, {"arguments", {{"steps", 1}}},
                             {"_meta", {{"progressToken", "ws-tok"}}}}}});
    send_ws(ws, {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
                 {"params", {{"name", "slow_countdown"}, {"arguments", {{"steps", 1}}}}}});
    std::vector<json> progress;
    int responses = 0;
    while (responses < 2) {
        json m = read_ws(ws);
        if (json_string_or(m, "method") == "notifications/progress") progress.push_back(m);
        else if (m.contains("id")) {
            ++responses;
            REQUIRE(m.contains("result"));
        }
    }
    REQUIRE_EQ(progress.size(), 1u);
    REQUIRE(progress[0]["params"]["progressToken"].is_string());
    REQUIRE_EQ(progress[0]["params"]["progressToken"].get<std::string>(), std::string("ws-tok"));
    ws.close(beast::websocket::close_code::normal);
}

// A 2026-07-28 request over WebSocket: no elicitation/create frame, the
// answer is an InputRequiredResult; the retry is a new request.
TEST_CASE("Integration/WebSocket MRTR: a 2026-07-28 request gets InputRequiredResult, not elicitation/create") {
    WsTestServer server;
    net::io_context cioc;
    WsClient ws(cioc);
    connect_ws(ws, server.port());
    json call = greet_me_call(1);
    call["params"]["_meta"] = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                               {"io.modelcontextprotocol/clientCapabilities", {{"elicitation", json::object()}}}};
    send_ws(ws, call);
    json first = read_ws(ws);  // the very next frame is the response, not a request
    REQUIRE_FALSE(first.contains("method"));
    REQUIRE_EQ(first["id"].get<int>(), 1);
    REQUIRE_EQ(first["result"]["resultType"].get<std::string>(), std::string("input_required"));
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(0));
    const std::string key = first["result"]["inputRequests"].begin().key();

    call["id"] = 2;
    call["params"]["inputResponses"] = {{key, {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}};
    call["params"]["requestState"] = first["result"]["requestState"];
    send_ws(ws, call);
    json result = read_ws_response(ws, 2);
    REQUIRE_EQ(result["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, Ada!"));
    ws.close(beast::websocket::close_code::normal);
}

TEST_CASE("Integration/WebSocket: a 2026-07-28 request without clientCapabilities gets -32602") {
    WsTestServer server;
    net::io_context cioc;
    WsClient ws(cioc);
    connect_ws(ws, server.port());
    json list = {{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/list"},
                 {"params", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}}}}}};
    send_ws(ws, list);
    json res = read_ws_response(ws, 7);
    REQUIRE_EQ(res["error"]["code"].get<int>(), -32602);
    REQUIRE_FALSE(res.contains("result"));
    // With capabilities it is served; without any _meta it is a session request.
    list["params"]["_meta"]["io.modelcontextprotocol/clientCapabilities"] = json::object();
    list["id"] = 8;
    send_ws(ws, list);
    REQUIRE(read_ws_response(ws, 8)["result"]["tools"].is_array());
    send_ws(ws, json{{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/list"}});
    REQUIRE(read_ws_response(ws, 9)["result"]["tools"].is_array());
    ws.close(beast::websocket::close_code::normal);
}

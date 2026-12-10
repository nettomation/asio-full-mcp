// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "transport/http_transport.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "dispatcher.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"

#include <thread>

// ============================================================================
// Integration tests: spin up a real McpServerState + plain-HTTP listener on
// a loopback port (via listen_loop(), the same code path run_server() uses) and
// drive it with a minimal synchronous Beast HTTP client, asserting on the
// actual JSON-RPC responses that come back over the wire. Unlike the other
// test files, these exercise http_transport.cpp and dispatcher.cpp together
// through real socket I/O rather than calling internals directly.
// ============================================================================

namespace {

// Minimal synchronous HTTP/1.1 client for POSTing a JSON-RPC body to
// /mcp and reading back a single JSON response object. Uses its own
// io_context so it never shares an event loop with the server under test.
struct HttpTestClient {
    unsigned short port;

    http::response<http::string_body> post_mcp(
        const json& body,
        const std::string& session_id = "",
        const std::string& protocol_version = ""
    ) {
        net::io_context ioc;
        tcp::resolver resolver(ioc);
        beast::tcp_stream stream(ioc);

        auto results = resolver.resolve("127.0.0.1", std::to_string(port));
        stream.connect(results);

        http::request<http::string_body> req{http::verb::post, "/mcp", 11};
        req.set(http::field::host, "127.0.0.1");
        req.set(http::field::content_type, "application/json");
        if (!session_id.empty()) {
            req.set("Mcp-Session-Id", session_id);
        }
        if (!protocol_version.empty()) {
            req.set("MCP-Protocol-Version", protocol_version);
        }
        req.body() = body.dump();
        req.prepare_payload();

        http::write(stream, req);

        beast::flat_buffer buffer;
        http::response<http::string_body> res;
        http::read(stream, buffer, res);

        beast::error_code ec;
        stream.socket().shutdown(tcp::socket::shutdown_both, ec);
        return res;
    }

    http::response<http::empty_body> delete_mcp(const std::string& session_id) {
        net::io_context ioc;
        tcp::resolver resolver(ioc);
        beast::tcp_stream stream(ioc);

        auto results = resolver.resolve("127.0.0.1", std::to_string(port));
        stream.connect(results);

        http::request<http::empty_body> req{http::verb::delete_, "/mcp", 11};
        req.set(http::field::host, "127.0.0.1");
        if (!session_id.empty()) {
            req.set("Mcp-Session-Id", session_id);
        }
        req.prepare_payload();

        http::write(stream, req);

        beast::flat_buffer buffer;
        http::response<http::empty_body> res;
        http::read(stream, buffer, res);

        beast::error_code ec;
        stream.socket().shutdown(tcp::socket::shutdown_both, ec);
        return res;
    }
};

// Starts a plaintext HTTP MCP server on an ephemeral loopback port, in a
// background thread, with the given McpServerState. Caller must call
// shutdown() (or let the destructor do it) before the state/ioc go out of
// scope. Returns the bound port once the acceptor is actually listening.
class RunningServer {
public:
    explicit RunningServer(McpServerState& state)
        : state_(state), ioc_(1) {
        acceptor_.emplace(ioc_, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0});
        port_ = acceptor_->local_endpoint().port();

        net::co_spawn(ioc_, listen_loop(*acceptor_, state_, nullptr), net::detached);

        thread_ = std::thread([this]() { ioc_.run(); });
    }

    ~RunningServer() {
        shutdown();
    }

    unsigned short port() const { return port_; }

    void shutdown() {
        if (!thread_.joinable()) return;

        state_.shutdown.initiate_shutdown();
        boost::system::error_code ec;
        if (acceptor_) {
            acceptor_->cancel(ec);
            acceptor_->close(ec);
        }
        state_.shutdown.force_close_remaining();

        ioc_.stop();
        thread_.join();
    }

private:
    McpServerState& state_;
    net::io_context ioc_;
    std::optional<tcp::acceptor> acceptor_;
    unsigned short port_ = 0;
    std::thread thread_;
};

// The demo tools/resources/prompts (multiply, slow_countdown, config://...)
// on an open /mcp (see test_helpers.hpp).
std::shared_ptr<McpServerState> make_full_state() {
    return asio_full_mcp::testing::make_server();
}

} // namespace

TEST_CASE("Integration/HTTP: initialize returns protocol info and Mcp-Session-Id") {
    auto state = make_full_state();
    RunningServer server(*state);
    HttpTestClient client{server.port()};

    json req = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params", {{"protocolVersion", "2025-03-26"}}}
    };

    auto res = client.post_mcp(req);
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE(res.find("Mcp-Session-Id") != res.end());

    json body = json::parse(res.body());
    REQUIRE_EQ(body["result"]["protocolVersion"].get<std::string>(), std::string("2025-03-26"));
    REQUIRE(body["result"]["capabilities"]["tools"]["listChanged"].get<bool>());
}

TEST_CASE("Integration/HTTP: tools/list without session header is rejected") {
    auto state = make_full_state();
    RunningServer server(*state);
    HttpTestClient client{server.port()};

    json req = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}};
    auto res = client.post_mcp(req);

    // Per MCP session lifecycle rules, non-initialize requests without a
    // valid Mcp-Session-Id must be rejected with 400.
    REQUIRE_EQ(res.result(), http::status::bad_request);
}

TEST_CASE("Integration/HTTP: full session lifecycle - initialize, tools/list, tools/call, terminate") {
    auto state = make_full_state();
    RunningServer server(*state);
    HttpTestClient client{server.port()};

    // 1. initialize -> capture session id
    json init_req = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params", {{"protocolVersion", "2025-03-26"}}}
    };
    auto init_res = client.post_mcp(init_req);
    REQUIRE_EQ(init_res.result(), http::status::ok);
    std::string session_id(init_res["Mcp-Session-Id"]);
    REQUIRE_FALSE(session_id.empty());

    // 2. tools/list with the session header -> should see the bundled "multiply" tool
    json list_req = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}};
    auto list_res = client.post_mcp(list_req, session_id);
    REQUIRE_EQ(list_res.result(), http::status::ok);

    json list_body = json::parse(list_res.body());
    bool found_multiply = false;
    for (const auto& tool : list_body["result"]["tools"]) {
        if (tool["name"].get<std::string>() == "multiply") found_multiply = true;
    }
    REQUIRE(found_multiply);

    // 3. tools/call "multiply" -> verify the actual computed result
    json call_req = {
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tools/call"},
        {"params", {{"name", "multiply"}, {"arguments", {{"a", 6}, {"b", 7}}}}}
    };
    auto call_res = client.post_mcp(call_req, session_id);
    REQUIRE_EQ(call_res.result(), http::status::ok);

    json call_body = json::parse(call_res.body());
    REQUIRE_EQ(call_body["result"]["content"][0]["text"].get<std::string>(), std::string("42.000000"));

    // 4. resources/read on the bundled config resource
    json resource_req = {
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "resources/read"},
        {"params", {{"uri", "config://server/settings"}}}
    };
    auto resource_res = client.post_mcp(resource_req, session_id);
    REQUIRE_EQ(resource_res.result(), http::status::ok);

    json resource_body = json::parse(resource_res.body());
    REQUIRE(resource_body["result"]["contents"][0]["text"].get<std::string>().find("asio-full-mcp") != std::string::npos);

    // 5. DELETE /mcp -> terminate the session
    auto del_res = client.delete_mcp(session_id);
    REQUIRE_EQ(del_res.result(), http::status::no_content);

    // 6. Using the now-terminated session again should fail with 404
    auto reuse_res = client.post_mcp(list_req, session_id);
    REQUIRE_EQ(reuse_res.result(), http::status::not_found);
}

TEST_CASE("Integration/HTTP: tools/call with unknown tool name returns a JSON-RPC error") {
    auto state = make_full_state();
    RunningServer server(*state);
    HttpTestClient client{server.port()};

    json init_req = {
        {"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
        {"params", {{"protocolVersion", "2025-03-26"}}}
    };
    auto init_res = client.post_mcp(init_req);
    std::string session_id(init_res["Mcp-Session-Id"]);

    json call_req = {
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tools/call"},
        {"params", {{"name", "does_not_exist"}}}
    };
    auto res = client.post_mcp(call_req, session_id);
    REQUIRE_EQ(res.result(), http::status::ok); // transport-level 200; error is in JSON-RPC body

    json body = json::parse(res.body());
    REQUIRE(body.contains("error"));
    REQUIRE_EQ(body["error"]["code"].get<int>(), -32602);
}

TEST_CASE("Integration/HTTP: unknown endpoint path returns 404") {
    auto state = make_full_state();
    RunningServer server(*state);

    net::io_context ioc;
    tcp::resolver resolver(ioc);
    beast::tcp_stream stream(ioc);
    auto results = resolver.resolve("127.0.0.1", std::to_string(server.port()));
    stream.connect(results);

    http::request<http::string_body> req{http::verb::post, "/not-mcp", 11};
    req.set(http::field::host, "127.0.0.1");
    req.body() = "{}";
    req.prepare_payload();
    http::write(stream, req);

    beast::flat_buffer buffer;
    http::response<http::string_body> res;
    http::read(stream, buffer, res);

    REQUIRE_EQ(res.result(), http::status::not_found);
}

// ---------------------------------------------------------------------------
// Regression: wrong JSON types from the client used to throw json::type_error
// out of the detached session coroutine (connection dropped without a
// response, shutdown slot leaked -> crash on SIGTERM).
// ---------------------------------------------------------------------------

// Server-side connection cleanup finishes shortly after the client hangs up.
static bool connections_drain(const McpServerState& state) {
    for (int i = 0; i < 100; ++i) {
        if (state.shutdown.active_count() == 0) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

TEST_CASE("Integration/HTTP: non-string method gets a response instead of dropping the connection") {
    auto state = make_full_state();
    RunningServer server(*state);
    HttpTestClient client{server.port()};

    auto res = client.post_mcp({{"jsonrpc", "2.0"}, {"id", 1}, {"method", 5}});
    REQUIRE_EQ(res.result(), http::status::bad_request);  // treated as non-initialize without session
    REQUIRE(connections_drain(*state));
}

TEST_CASE("Integration/HTTP: wrong param types become JSON-RPC errors") {
    auto state = make_full_state();
    RunningServer server(*state);
    HttpTestClient client{server.port()};

    // Non-string protocolVersion on initialize: negotiated like a missing one.
    auto init = client.post_mcp({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                                 {"params", {{"protocolVersion", 5}}}});
    REQUIRE_EQ(init.result(), http::status::ok);
    std::string sid(init["Mcp-Session-Id"]);
    REQUIRE(!sid.empty());

    // Non-string tool name -> "Unknown tool" error, not a dropped connection.
    auto bad_name = client.post_mcp({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
                                     {"params", {{"name", 5}}}}, sid);
    REQUIRE_EQ(bad_name.result(), http::status::ok);
    REQUIRE(json::parse(bad_name.body()).contains("error"));

    // Wrong argument type inside a tool handler (multiply expects numbers).
    auto bad_args = client.post_mcp({{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"},
                                     {"params", {{"name", "multiply"}, {"arguments", {{"a", "x"}, {"b", 2}}}}}}, sid);
    REQUIRE_EQ(bad_args.result(), http::status::ok);
    json body = json::parse(bad_args.body());
    REQUIRE(body.contains("error") || body["result"].value("isError", false));
    REQUIRE(connections_drain(*state));
}

TEST_CASE("Integration/HTTP: MCP-Protocol-Version header") {
    auto state = make_full_state();
    RunningServer server(*state);
    HttpTestClient client{server.port()};

    // initialize is never rejected for its header: the version is negotiated in the body.
    auto init = client.post_mcp({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                                 {"params", {{"protocolVersion", "2025-06-18"}}}}, "", "2099-01-01");
    REQUIRE_EQ(init.result(), http::status::ok);
    REQUIRE_EQ(json::parse(init.body())["result"]["protocolVersion"].get<std::string>(), std::string("2025-06-18"));
    const std::string sid(init["Mcp-Session-Id"]);

    const json list = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}};
    REQUIRE_EQ(client.post_mcp(list, sid, "2025-06-18").result(), http::status::ok);
    REQUIRE_EQ(client.post_mcp(list, sid).result(), http::status::ok);  // no header: 2025-03-26 assumed
    auto bad = client.post_mcp(list, sid, "2099-01-01");
    REQUIRE_EQ(bad.result(), http::status::bad_request);
    // UnsupportedProtocolVersionError, so dual-era clients see a modern
    // server and retry with a supported revision instead of falling back.
    json err = json::parse(bad.body());
    REQUIRE_EQ(err["id"].get<int>(), 2);
    REQUIRE_EQ(err["error"]["code"].get<int>(), -32022);
    REQUIRE_EQ(err["error"]["data"]["requested"].get<std::string>(), std::string("2099-01-01"));
    REQUIRE(bad.body().find("2026-07-28") != std::string::npos);
    REQUIRE(bad.body().find("2025-11-25") != std::string::npos);
}

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "transport/http_transport.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/testing/oauth_test_helpers.hpp"

#include <thread>

// HTTP routes registered by plugins (http_routes.hpp) and how the HTTP
// transport serves them next to /mcp.

namespace {

struct RouteTestServer {
    std::shared_ptr<McpServerState> state;
    net::io_context ioc{1};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::thread thread;

    explicit RouteTestServer(std::shared_ptr<McpServerState> s) : state(std::move(s)) {
        net::co_spawn(ioc, listen_loop(acceptor, *state, nullptr), net::detached);
        thread = std::thread([this] { ioc.run(); });
    }
    ~RouteTestServer() {
        state->shutdown.initiate_shutdown();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }

    http::response<http::string_body> request(http::verb verb, const std::string& target,
                                              const std::string& body = "") {
        net::io_context cioc;
        beast::tcp_stream stream(cioc);
        stream.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), acceptor.local_endpoint().port()});
        http::request<http::string_body> req{verb, target, 11};
        req.set(http::field::host, "127.0.0.1");
        req.keep_alive(false);
        if (!body.empty()) {
            req.set(http::field::content_type, "application/json");
            req.set(http::field::accept, "application/json, text/event-stream");
            req.body() = body;
            req.prepare_payload();
        }
        http::write(stream, req);
        beast::flat_buffer buffer;
        http::response<http::string_body> res;
        http::read(stream, buffer, res);
        return res;
    }
};

net::awaitable<http::response<http::string_body>> status_page(const HttpRouteRequest& r) {
    http::response<http::string_body> res{http::status::ok, r.req.version()};
    res.set(http::field::content_type, "text/plain");
    res.body() = std::string("ok tls=") + (r.tls ? "1" : "0") + " loopback=" + (r.peer.is_loopback() ? "1" : "0");
    co_return res;
}

} // namespace

TEST_CASE("HttpRouteRegistry: register_route, find, replace, reserved paths") {
    HttpRouteRegistry routes;
    routes.register_route({.path = "/status", .handler = status_page});
    REQUIRE(routes.find("/status") != nullptr);
    REQUIRE(routes.find("/other") == nullptr);
    routes.register_route({.path = "/status", .handler = status_page});  // replace, not duplicate
    REQUIRE_EQ(routes.paths().size(), 1u);

    for (const char* bad : {"/mcp", "", "status"}) {
        bool threw = false;
        try {
            routes.register_route({.path = bad, .handler = status_page});
        } catch (const std::invalid_argument&) { threw = true; }
        REQUIRE(threw);
    }
}

TEST_CASE("HttpRouteRegistry: unlisted routes are served but not listed") {
    HttpRouteRegistry routes;
    routes.register_route({.path = "/status", .handler = status_page});
    routes.register_route({.path = "/hidden", .handler = status_page, .listed = false});
    REQUIRE(routes.find("/hidden") != nullptr);
    REQUIRE_EQ(routes.paths(), std::vector<std::string>{"/status"});
    // Re-registering as listed lists it again.
    routes.register_route({.path = "/hidden", .handler = status_page});
    REQUIRE_EQ(routes.paths().size(), 2u);
}

TEST_CASE("HttpRouteRegistry: safe_host accepts host names only") {
    REQUIRE_EQ(safe_host("example.com:8443", "X"), std::string("example.com:8443"));
    REQUIRE_EQ(safe_host("[::1]:80", "X"), std::string("[::1]:80"));
    REQUIRE_EQ(safe_host("evil.com/\"><script>", "X"), std::string("X"));
    REQUIRE_EQ(safe_host("", "X"), std::string("X"));
}

TEST_CASE("Integration/Routes: a plugin route is served; query string ignored") {
    auto state = build_default_server(1, false, true);
    state->http_routes.register_route({.path = "/status", .handler = status_page});
    RouteTestServer server(state);

    auto res = server.request(http::verb::get, "/status?x=1");
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(res.body(), std::string("ok tls=0 loopback=1"));

    // Unknown paths list what is available.
    auto missing = server.request(http::verb::get, "/nope");
    REQUIRE_EQ(missing.result(), http::status::not_found);
    REQUIRE(missing.body().find("/mcp") != std::string::npos);
    REQUIRE(missing.body().find("/status") != std::string::npos);
}

TEST_CASE("Integration/Routes: sign-in routes come with a plugin's OAuth provider") {
    auto state = asio_full_mcp::testing::oauth::make_state([](McpServerState& s) {
        mcp_oauth::enable_oauth_server(s, asio_full_mcp::testing::oauth::fake_provider());
    });
    REQUIRE(state->http_routes.find("/authorize") != nullptr);
    REQUIRE(state->http_routes.find("/token") != nullptr);

    // A server without such a plugin has neither, and no front page.
    auto bare = std::make_shared<McpServerState>();
    bare->wire_list_changed_notifications();
    REQUIRE(bare->http_routes.find("/authorize") == nullptr);
    RouteTestServer server(bare);
    REQUIRE_EQ(server.request(http::verb::get, "/").result(), http::status::not_found);
}

TEST_CASE("Integration/Routes: /mcp with a query string reaches the MCP endpoint") {
    auto state = asio_full_mcp::testing::make_server();
    RouteTestServer server(state);
    auto res = server.request(http::verb::post, "/mcp?client=x",
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})");
    REQUIRE_EQ(res.result(), http::status::ok);  // used to be 404
}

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

// Echoes what the handler sees: path, subpath and the query parameters.
net::awaitable<http::response<http::string_body>> echo_page(const HttpRouteRequest& r) {
    http::response<http::string_body> res{http::status::ok, r.req.version()};
    res.set(http::field::content_type, "text/plain");
    std::string body = "path=" + std::string(r.path) + " sub=" + std::string(r.subpath);
    for (const auto& [k, v] : r.query.items()) body += " [" + k + "=" + v + "]";
    res.body() = body;
    co_return res;
}

std::string subpath_of(const HttpRouteRegistry& routes, std::string_view path) {
    auto m = routes.match(path);
    return m ? "<" + std::string(m->subpath) + ">" : "none";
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

TEST_CASE("HttpRouteRegistry: prefix routes match the prefix and everything below it") {
    HttpRouteRegistry routes;
    routes.register_route({.path = "/api/*", .handler = echo_page});
    REQUIRE_EQ(subpath_of(routes, "/api"), std::string("<>"));
    REQUIRE_EQ(subpath_of(routes, "/api/"), std::string("<>"));
    REQUIRE_EQ(subpath_of(routes, "/api/x"), std::string("<x>"));
    REQUIRE_EQ(subpath_of(routes, "/api/x/y%20z"), std::string("<x/y%20z>"));  // raw, not decoded
    REQUIRE_EQ(subpath_of(routes, "/apix"), std::string("none"));
    REQUIRE_EQ(subpath_of(routes, "/"), std::string("none"));
    REQUIRE(routes.find("/api/x") != nullptr);
}

TEST_CASE("HttpRouteRegistry: exact beats prefix, longest prefix wins") {
    HttpRouteRegistry routes;
    int hit = 0;
    auto tagged = [&hit](int tag) -> HttpRouteHandler {
        return [&hit, tag](const HttpRouteRequest& r) -> net::awaitable<HttpResponse> {
            hit = tag;
            co_return text_response(r.req.version(), http::status::ok, "", true);
        };
    };
    routes.register_route({.path = "/*", .handler = tagged(1)});
    routes.register_route({.path = "/api/*", .handler = tagged(2)});
    routes.register_route({.path = "/api/v2/*", .handler = tagged(3)});
    routes.register_route({.path = "/api/v2/status", .handler = tagged(4)});
    routes.register_route({.path = "/api/v2", .handler = tagged(5)});

    auto which = [&](std::string_view path) {
        hit = 0;
        auto m = routes.match(path);
        if (!m) return 0;
        http::request<http::string_body> req{http::verb::get, std::string(path), 11};
        run((*m->handler)(HttpRouteRequest{req, net::ip::make_address("127.0.0.1"), false}));
        return hit;
    };
    REQUIRE_EQ(which("/api/v2/status"), 4);
    REQUIRE_EQ(which("/api/v2"), 5);
    REQUIRE_EQ(which("/api/v2/"), 3);
    REQUIRE_EQ(which("/api/v2/other"), 3);
    REQUIRE_EQ(which("/api/v1"), 2);
    REQUIRE_EQ(which("/api"), 2);
    REQUIRE_EQ(which("/"), 1);
    REQUIRE_EQ(which("/x/y"), 1);
    REQUIRE_EQ(subpath_of(routes, "/x/y"), std::string("<x/y>"));
    REQUIRE_EQ(subpath_of(routes, "/api/v2/a/b"), std::string("<a/b>"));
    REQUIRE_EQ(which("/mcp"), 0);  // never a route, even with a catch-all
}

TEST_CASE("HttpRouteRegistry: invalid prefix paths are rejected, prefixes are listed") {
    HttpRouteRegistry routes;
    for (const char* bad : {"/mcp/*", "*", "/api*", "/a/*/b", "/a/**"}) {
        bool threw = false;
        try {
            routes.register_route({.path = bad, .handler = echo_page});
        } catch (const std::invalid_argument&) { threw = true; }
        REQUIRE(threw);
    }
    routes.register_route({.path = "/api/*", .handler = echo_page});
    routes.register_route({.path = "/status", .handler = echo_page});
    REQUIRE_EQ(routes.paths(), (std::vector<std::string>{"/api/*", "/status"}));
    auto res = endpoint_not_found(11, routes);
    REQUIRE_EQ(res.body(), std::string("Endpoint not found. Available: /mcp, /api/*, /status"));
}

TEST_CASE("QueryParams: decoding, repeats, empty values, bad escapes") {
    QueryParams q("a=1&b=x+y&a=2&c=&d&e=%20%41%2b&f=%zz%&g=50%2&&h%3D=v");
    REQUIRE_EQ(q.get("a").value_or("?"), std::string("1"));
    REQUIRE_EQ(q.all("a"), (std::vector<std::string>{"1", "2"}));
    REQUIRE_EQ(q.get("b").value_or("?"), std::string("x y"));
    REQUIRE_EQ(q.get("c").value_or("?"), std::string(""));
    REQUIRE_EQ(q.get("d").value_or("?"), std::string(""));
    REQUIRE_EQ(q.get("e").value_or("?"), std::string(" A+"));
    REQUIRE_EQ(q.get("f").value_or("?"), std::string("%zz%"));
    REQUIRE_EQ(q.get("g").value_or("?"), std::string("50%2"));
    REQUIRE_EQ(q.get("h=").value_or("?"), std::string("v"));
    REQUIRE(!q.get("missing").has_value());
    REQUIRE(q.all("missing").empty());
    REQUIRE_EQ(q.items().size(), 9u);
    REQUIRE(QueryParams("").empty());
    REQUIRE(QueryParams("&&").empty());
}

TEST_CASE("Integration/Routes: prefix routes get path, subpath and query; core routes win") {
    auto state = asio_full_mcp::testing::oauth::make_state([](McpServerState& s) {
        mcp_oauth::enable_oauth_server(s, asio_full_mcp::testing::oauth::fake_provider());
    });
    state->http_routes.register_route({.path = "/*", .handler = echo_page});
    state->http_routes.register_route({.path = "/api/*", .handler = echo_page});
    state->http_routes.register_route({.path = "/status", .handler = status_page});
    RouteTestServer server(state);

    auto res = server.request(http::verb::get, "/api/x/y%2F?q=a+b&q=%41&n");
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(res.body(), std::string("path=/api/x/y%2F sub=x/y%2F [q=a b] [q=A] [n=]"));

    REQUIRE_EQ(server.request(http::verb::get, "/api").body(), std::string("path=/api sub="));
    REQUIRE_EQ(server.request(http::verb::get, "/other/page").body(), std::string("path=/other/page sub=other/page"));
    REQUIRE_EQ(server.request(http::verb::get, "/status?x=1").body(), std::string("ok tls=0 loopback=1"));

    // The catch-all does not capture /mcp or the core OAuth routes.
    auto meta = server.request(http::verb::get, "/.well-known/oauth-authorization-server");
    REQUIRE_EQ(meta.result(), http::status::ok);
    REQUIRE(meta.body().find("authorization_endpoint") != std::string::npos);
    auto mcp = server.request(http::verb::get, "/mcp");
    REQUIRE(mcp.body().find("path=") == std::string::npos);
}

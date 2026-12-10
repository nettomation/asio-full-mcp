// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "transport/http_transport.hpp"
#include "asio_full_mcp/mcp_auth.hpp"

#include <thread>

// Bearer-token protection of /mcp (mcp_auth.hpp): the 401 challenge that
// starts a client's OAuth sign-in, and the RFC 9728 metadata document.

namespace {

struct AuthTestServer {
    std::shared_ptr<McpServerState> state;
    net::io_context ioc{1};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::thread thread;

    explicit AuthTestServer(std::shared_ptr<McpServerState> s) : state(std::move(s)) {
        // The requests below name this host (it appears in the metadata URLs).
        state->host_validation.allowed_hosts.push_back("mcp.example.test");
        net::co_spawn(ioc, listen_loop(acceptor, *state, nullptr), net::detached);
        thread = std::thread([this] { ioc.run(); });
    }
    ~AuthTestServer() {
        state->shutdown.initiate_shutdown();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }

    http::response<http::string_body> request(http::verb verb, const std::string& target,
                                              const std::string& body = "",
                                              const std::string& authorization = "",
                                              bool websocket_upgrade = false) {
        net::io_context cioc;
        beast::tcp_stream stream(cioc);
        stream.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), acceptor.local_endpoint().port()});
        http::request<http::string_body> req{verb, target, 11};
        req.set(http::field::host, "mcp.example.test");
        req.keep_alive(false);
        if (!authorization.empty()) req.set(http::field::authorization, authorization);
        if (websocket_upgrade) {
            req.set(http::field::connection, "Upgrade");
            req.set(http::field::upgrade, "websocket");
            req.set(http::field::sec_websocket_version, "13");
            req.set(http::field::sec_websocket_key, "dGhlIHNhbXBsZSBub25jZQ==");
        }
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

const std::string kInitialize =
    R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})";

std::shared_ptr<McpServerState> protected_server() {
    auto state = std::make_shared<McpServerState>();
    state->wire_list_changed_notifications();
    enable_mcp_auth(*state, McpAuthConfig{
        [](std::string_view token) { return token == "good-token"; },
        "", {"example-scope"}, "Test resource"});
    return state;
}

std::string header(const http::response<http::string_body>& res, http::field f) {
    auto it = res.find(f);
    return it == res.end() ? "" : std::string(it->value());
}

} // namespace

TEST_CASE("McpAuth: metadata document and challenge") {
    McpAuthConfig cfg{[](std::string_view) { return true; }, "", {"a", "b"}, "Name"};
    json doc = protected_resource_metadata(cfg, "https://srv.example");
    REQUIRE_EQ(doc["resource"].get<std::string>(), std::string("https://srv.example/mcp"));
    REQUIRE_EQ(doc["authorization_servers"][0].get<std::string>(), std::string("https://srv.example"));
    REQUIRE_EQ(doc["bearer_methods_supported"][0].get<std::string>(), std::string("header"));
    REQUIRE_EQ(doc["scopes_supported"].size(), std::size_t(2));
    REQUIRE_EQ(doc["resource_name"].get<std::string>(), std::string("Name"));

    cfg.authorization_server = "https://login.example";
    REQUIRE_EQ(protected_resource_metadata(cfg, "https://srv.example")["authorization_servers"][0]
                   .get<std::string>(), std::string("https://login.example"));

    REQUIRE_EQ(mcp_auth_challenge(cfg, "https://srv.example", false),
               std::string(R"(Bearer resource_metadata="https://srv.example/.well-known/oauth-protected-resource", scope="a b")"));
    REQUIRE(mcp_auth_challenge(cfg, "https://srv.example", true).find(R"(error="invalid_token")") != std::string::npos);

    McpServerState state;
    bool threw = false;
    try { enable_mcp_auth(state, McpAuthConfig{}); } catch (const std::invalid_argument&) { threw = true; }
    REQUIRE(threw);  // a validator is mandatory
}

TEST_CASE("McpAuth: public_origin uses the Host header, filtered") {
    http::request<http::string_body> req{http::verb::get, "/", 11};
    req.set(http::field::host, "srv.example:8443");
    const auto loopback = net::ip::make_address("127.0.0.1");
    REQUIRE_EQ(public_origin(loopback, req, true), std::string("https://srv.example:8443"));
    REQUIRE_EQ(public_origin(loopback, req, false), std::string("http://srv.example:8443"));
    req.set(http::field::host, "evil.example/\"><script>");
    REQUIRE_EQ(public_origin(loopback, req, true), std::string("https://localhost"));
}

TEST_CASE("Integration/McpAuth: without enable_mcp_auth /mcp stays open") {
    auto state = std::make_shared<McpServerState>();
    state->wire_list_changed_notifications();
    AuthTestServer server(state);
    REQUIRE_EQ(server.request(http::verb::post, "/mcp", kInitialize).result(), http::status::ok);
    REQUIRE_EQ(server.request(http::verb::get, "/.well-known/oauth-protected-resource").result(),
               http::status::not_found);
}

TEST_CASE("Integration/McpAuth: /mcp needs a valid bearer token") {
    AuthTestServer server(protected_server());

    auto missing = server.request(http::verb::post, "/mcp", kInitialize);
    REQUIRE_EQ(missing.result(), http::status::unauthorized);
    REQUIRE_EQ(header(missing, http::field::www_authenticate),
               std::string(R"(Bearer resource_metadata="http://mcp.example.test/.well-known/oauth-protected-resource", scope="example-scope")"));
    REQUIRE_EQ(json::parse(missing.body())["error"].get<std::string>(), std::string("unauthorized"));

    auto wrong = server.request(http::verb::post, "/mcp", kInitialize, "Bearer bad-token");
    REQUIRE_EQ(wrong.result(), http::status::unauthorized);
    REQUIRE(header(wrong, http::field::www_authenticate).find(R"(error="invalid_token")") != std::string::npos);

    auto not_bearer = server.request(http::verb::post, "/mcp", kInitialize, "Basic Zm9vOmJhcg==");
    REQUIRE_EQ(not_bearer.result(), http::status::unauthorized);

    auto ok = server.request(http::verb::post, "/mcp?x=1", kInitialize, "Bearer good-token");
    REQUIRE_EQ(ok.result(), http::status::ok);
    REQUIRE(ok.find("Mcp-Session-Id") != ok.end());

    // Every method on /mcp, and WebSocket upgrades on any path.
    REQUIRE_EQ(server.request(http::verb::get, "/mcp").result(), http::status::unauthorized);
    REQUIRE_EQ(server.request(http::verb::delete_, "/mcp").result(), http::status::unauthorized);
    REQUIRE_EQ(server.request(http::verb::get, "/mcp", "", "", true).result(), http::status::unauthorized);
    REQUIRE_EQ(server.request(http::verb::get, "/other", "", "", true).result(), http::status::unauthorized);
}

TEST_CASE("Integration/McpAuth: metadata is served, plugin pages stay public") {
    auto state = protected_server();
    state->http_routes.register_route({
        .path = "/",
        .handler = [](const HttpRouteRequest& r) -> net::awaitable<http::response<http::string_body>> {
            http::response<http::string_body> res{http::status::ok, r.req.version()};
            res.body() = "front page";
            co_return res;
        },
    });
    AuthTestServer server(state);

    for (const std::string path : {"/.well-known/oauth-protected-resource",
                                   "/.well-known/oauth-protected-resource/mcp"}) {
        auto res = server.request(http::verb::get, path);
        REQUIRE_EQ(res.result(), http::status::ok);
        REQUIRE_EQ(header(res, http::field::content_type), std::string("application/json"));
        json doc = json::parse(res.body());
        REQUIRE_EQ(doc["resource"].get<std::string>(), std::string("http://mcp.example.test/mcp"));
        REQUIRE_EQ(doc["authorization_servers"][0].get<std::string>(), std::string("http://mcp.example.test"));
    }
    REQUIRE_EQ(server.request(http::verb::post, "/.well-known/oauth-protected-resource", "{}").result(),
               http::status::method_not_allowed);

    auto page = server.request(http::verb::get, "/");
    REQUIRE_EQ(page.result(), http::status::ok);
    REQUIRE_EQ(page.body(), std::string("front page"));
}

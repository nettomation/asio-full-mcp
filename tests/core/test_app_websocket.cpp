// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/websocket_routes.hpp"
#include "transport/http_transport.hpp"

#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <thread>

// Application WebSocket endpoints (websocket_routes.hpp) end to end: a real
// listener on a loopback port, Beast clients.

namespace websocket = beast::websocket;

namespace {

bool wait_for(const std::function<bool()>& pred) {
    for (int i = 0; i < 500; ++i) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

// A self-signed certificate + key made at run time (no key file in the repo).
std::pair<std::string, std::string> make_test_certificate() {
    EVP_PKEY* key = nullptr;
    EVP_PKEY_CTX* kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
    EVP_PKEY_keygen_init(kctx);
    EVP_PKEY_CTX_set_ec_paramgen_curve_nid(kctx, NID_X9_62_prime256v1);
    EVP_PKEY_keygen(kctx, &key);
    EVP_PKEY_CTX_free(kctx);
    X509* cert = X509_new();
    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert), -3600);
    X509_gmtime_adj(X509_getm_notAfter(cert), 3600);
    X509_set_pubkey(cert, key);
    X509_NAME* name = X509_get_subject_name(cert);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
    X509_set_issuer_name(cert, name);
    X509_sign(cert, key, EVP_sha256());
    auto to_pem = [](auto write) {
        BIO* bio = BIO_new(BIO_s_mem());
        write(bio);
        char* data = nullptr;
        const long len = BIO_get_mem_data(bio, &data);
        std::string out(data, static_cast<std::size_t>(len));
        BIO_free(bio);
        return out;
    };
    std::string cert_pem = to_pem([&](BIO* b) { PEM_write_bio_X509(b, cert); });
    std::string key_pem = to_pem([&](BIO* b) { PEM_write_bio_PrivateKey(b, key, nullptr, nullptr, 0, nullptr, nullptr); });
    X509_free(cert);
    EVP_PKEY_free(key);
    return {cert_pem, key_pem};
}

struct AppWsServer {
    std::shared_ptr<McpServerState> state = asio_full_mcp::testing::make_server();
    std::optional<ssl::context> ssl_ctx;
    net::io_context ioc{2};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::vector<std::thread> threads;

    explicit AppWsServer(bool tls = false) {
        if (tls) {
            const auto [cert, key] = make_test_certificate();
            ssl_ctx.emplace(ssl::context::tls_server);
            ssl_ctx->use_certificate_chain(net::buffer(cert));
            ssl_ctx->use_private_key(net::buffer(key), ssl::context::pem);
        }
    }
    void start() {
        net::co_spawn(ioc, listen_loop(acceptor, *state, ssl_ctx ? &*ssl_ctx : nullptr), net::detached);
        for (int i = 0; i < 2; ++i) threads.emplace_back([this] { ioc.run(); });
    }
    ~AppWsServer() {
        state->shutdown.initiate_shutdown();
        state->notifications.close_all();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        // Let every app connection end (on_close, I/O objects released)
        // before the io_context stops. active_count() is no help here:
        // force_close_remaining() empties it at once.
        wait_for([&] {
            for (const auto& path : state->websocket_routes.paths()) {
                const auto route = state->websocket_routes.match(path);
                if (route && route->open_connections.load() > 0) return false;
            }
            return true;
        });
        ioc.stop();
        for (auto& t : threads) t.join();
    }
    unsigned short port() const { return acceptor.local_endpoint().port(); }
};

// A WebSocket client whose reads give up after a few seconds.
struct Client {
    net::io_context ioc;
    websocket::stream<beast::tcp_stream> ws{ioc};

    // Connects and upgrades; returns the server's response to the upgrade
    // (101 on success).
    http::status connect(unsigned short port, const std::string& target, const std::string& origin = {},
                         std::string* body = nullptr) {
        beast::get_lowest_layer(ws).connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), port});
        if (!origin.empty()) {
            ws.set_option(websocket::stream_base::decorator(
                [origin](websocket::request_type& req) { req.set(http::field::origin, origin); }));
        }
        websocket::response_type res;
        boost::system::error_code ec;
        ws.handshake(res, "127.0.0.1:" + std::to_string(port), target, ec);
        if (body) *body = res.body();
        return res.result();
    }
    void send(const std::string& text) {
        ws.text(true);
        ws.write(net::buffer(text));
    }
    // The next message, or nullopt with `ec` set (websocket::error::closed
    // after a close frame; ws.reason() then has the code).
    std::optional<std::string> read(boost::system::error_code& ec) {
        beast::flat_buffer buffer;
        bool done = false;
        ws.async_read(buffer, [&](boost::system::error_code e, std::size_t) { ec = e; done = true; });
        ioc.restart();
        ioc.run_for(std::chrono::seconds(10));
        if (!done) {
            beast::get_lowest_layer(ws).close();
            ioc.restart();
            ioc.run();
            ec = beast::error::timeout;
        }
        if (ec) return std::nullopt;
        return beast::buffers_to_string(buffer.data());
    }
    std::string read() {
        boost::system::error_code ec;
        auto m = read(ec);
        if (!m) throw std::runtime_error("read failed: " + ec.message());
        return *m;
    }
    // Reads until the server's close frame; returns its code (0 if none).
    int read_close_code() {
        boost::system::error_code ec;
        while (read(ec)) {}
        return ec == websocket::error::closed ? static_cast<int>(ws.reason().code) : 0;
    }
};

// Counts the callbacks of a route.
struct Events {
    std::atomic<int> opened{0};
    std::atomic<int> closed{0};
    std::mutex mutex;
    std::vector<boost::system::error_code> close_codes;
    std::vector<WebSocketConnectionPtr> connections;

    WebSocketHandler echo_handler() {
        return WebSocketHandler{
            .authorize = {},
            .on_open = [this](const WebSocketConnectionPtr& c) {
                std::lock_guard lock(mutex);
                connections.push_back(c);
                ++opened;
            },
            .on_message = [](const WebSocketConnectionPtr& c, std::string msg, bool) -> net::awaitable<void> {
                c->send_text(std::move(msg));
                co_return;
            },
            .on_close = [this](const WebSocketConnectionPtr&, boost::system::error_code ec) {
                std::lock_guard lock(mutex);
                close_codes.push_back(ec);
                ++closed;
            },
        };
    }
    WebSocketConnectionPtr connection(std::size_t i) {
        std::lock_guard lock(mutex);
        return connections.at(i);
    }
};

} // namespace

TEST_CASE("WebSocketRouteRegistry: exact paths, reserved and invalid paths") {
    WebSocketRouteRegistry routes;
    routes.register_route({.path = "/ws", .handler = {}});
    REQUIRE(routes.match("/ws") != nullptr);
    REQUIRE(routes.match("/ws/x") == nullptr);
    REQUIRE(routes.match("/mcp") == nullptr);
    routes.register_route({.path = "/ws", .handler = {}});  // replaces
    REQUIRE_EQ(routes.paths().size(), 1u);
    for (const char* bad : {"/mcp", "", "ws", "/ws/*", "/ws?x"}) {
        bool threw = false;
        try {
            routes.register_route({.path = bad, .handler = {}});
        } catch (const std::invalid_argument&) { threw = true; }
        REQUIRE(threw);
    }
}

TEST_CASE("websocket_same_origin: host and port must match, default ports ignored") {
    REQUIRE(websocket_same_origin("http://example.com", "example.com"));
    REQUIRE(websocket_same_origin("http://example.com", "example.com:80"));
    REQUIRE(websocket_same_origin("https://Example.COM:443", "example.com"));
    REQUIRE(websocket_same_origin("http://127.0.0.1:8080", "127.0.0.1:8080"));
    REQUIRE(websocket_same_origin("https://[::1]:8443", "[::1]:8443"));
    REQUIRE(!websocket_same_origin("http://127.0.0.1:8081", "127.0.0.1:8080"));
    REQUIRE(!websocket_same_origin("https://example.com", "example.com:80"));
    REQUIRE(!websocket_same_origin("http://evil.example", "example.com"));
    REQUIRE(!websocket_same_origin("http://example.com.evil.example", "example.com"));
    REQUIRE(!websocket_same_origin("null", "example.com"));
    REQUIRE(!websocket_same_origin("http://user@example.com", "example.com"));
    REQUIRE(!websocket_same_origin("http://example.com/path", "example.com"));
    REQUIRE(!websocket_same_origin("file://example.com", "example.com"));
    REQUIRE(!websocket_same_origin("http://example.com", ""));
}

TEST_CASE("App WebSocket: echo; connection sees path, query, headers; on_close once after client close") {
    Events events;
    std::string seen;
    auto handler = events.echo_handler();
    handler.on_open = [&](const WebSocketConnectionPtr& c) {
        seen = std::string(c->path()) + " q=" + c->query().get("room").value_or("") + " upgrade=" +
               std::string(c->upgrade_request()[http::field::upgrade]) + " tls=" + (c->tls() ? "1" : "0") +
               " loopback=" + (c->peer().is_loopback() ? "1" : "0") + " id=" + (c->id() != 0 ? "set" : "0");
        ++events.opened;
    };
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws/echo", .handler = handler});
    server.start();
    {
        Client client;
        REQUIRE(client.connect(server.port(), "/ws/echo?room=a+b") == http::status::switching_protocols);
        client.send("hello");
        REQUIRE_EQ(client.read(), std::string("hello"));
        REQUIRE_EQ(seen, std::string("/ws/echo q=a b upgrade=websocket tls=0 loopback=1 id=set"));
        client.ws.close(websocket::close_code::normal);
    }
    REQUIRE(wait_for([&] { return events.closed == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE_EQ(events.closed.load(), 1);
    REQUIRE(events.close_codes.at(0) == websocket::error::closed);
    // Nothing of MCP was involved.
    REQUIRE_EQ(server.state->sessions.active_session_count(), 0u);
}

TEST_CASE("App WebSocket: 1000 messages each way arrive in order") {
    std::vector<int> received;
    AppWsServer server;
    server.state->websocket_routes.register_route({
        .path = "/ws",
        .handler = {.on_message = [&](const WebSocketConnectionPtr& c, std::string msg, bool is_text) -> net::awaitable<void> {
            received.push_back(is_text ? std::stoi(msg) : -1);  // no REQUIRE on the server thread
            // A suspension point: the next message must still wait for us.
            // (Not a short timer: on Windows a timer waits at least one
            // ~15 ms scheduler tick, 1000 of them exceed the client's
            // 10 s read limit.)
            co_await net::post(co_await net::this_coro::executor, net::use_awaitable);
            if (received.size() == 1000) {
                for (int i = 0; i < 1000; ++i) c->send_text(std::to_string(i));
            }
        }},
    });
    server.start();
    Client client;
    REQUIRE(client.connect(server.port(), "/ws") == http::status::switching_protocols);
    for (int i = 0; i < 1000; ++i) client.send(std::to_string(i));
    for (int i = 0; i < 1000; ++i) REQUIRE_EQ(client.read(), std::to_string(i));
    REQUIRE_EQ(received.size(), 1000u);
    for (int i = 0; i < 1000; ++i) REQUIRE_EQ(received[static_cast<std::size_t>(i)], i);
}

TEST_CASE("App WebSocket: authorize rejection answers with its status and never upgrades") {
    Events events;
    auto handler = events.echo_handler();
    handler.authorize = [](const HttpRouteRequest& r) -> net::awaitable<std::optional<HttpResponse>> {
        if (r.query.get("token") == std::optional<std::string>("good")) co_return std::nullopt;
        co_return text_response(r.req.version(), http::status::unauthorized, "sign in first", false);
    };
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = handler});
    server.start();
    {
        Client client;
        std::string body;
        REQUIRE(client.connect(server.port(), "/ws?token=bad", {}, &body) == http::status::unauthorized);
        REQUIRE_EQ(body, std::string("sign in first"));
    }
    {
        Client client;
        REQUIRE(client.connect(server.port(), "/ws?token=good") == http::status::switching_protocols);
        client.send("x");
        REQUIRE_EQ(client.read(), std::string("x"));
    }
    REQUIRE(wait_for([&] { return events.closed == 1; }));
    REQUIRE_EQ(events.opened.load(), 1);
}

TEST_CASE("App WebSocket: a cross-origin upgrade gets 403 unless require_same_origin is off") {
    Events events;
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = events.echo_handler()});
    server.state->websocket_routes.register_route({.path = "/open", .handler = events.echo_handler(),
                                                   .options = {.require_same_origin = false}});
    server.start();
    const std::string same = "http://127.0.0.1:" + std::to_string(server.port());
    const std::string other_port = "http://127.0.0.1:" + std::to_string(server.port() + 1);
    {
        Client c;
        REQUIRE(c.connect(server.port(), "/ws", other_port) == http::status::forbidden);
    }
    {
        Client c;  // allowed host, but not the page's origin
        REQUIRE(c.connect(server.port(), "/ws", "http://localhost:" + std::to_string(server.port())) ==
                http::status::forbidden);
    }
    {
        Client c;
        REQUIRE(c.connect(server.port(), "/ws", same) == http::status::switching_protocols);
    }
    {
        Client c;  // non-browser client: no Origin
        REQUIRE(c.connect(server.port(), "/ws") == http::status::switching_protocols);
    }
    {
        Client c;
        REQUIRE(c.connect(server.port(), "/open", other_port) == http::status::switching_protocols);
    }
    REQUIRE(wait_for([&] { return events.opened == 3; }));
}

TEST_CASE("App WebSocket: max_connections answers 503 beyond the limit") {
    Events events;
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = events.echo_handler(),
                                                   .options = {.max_connections = 1}});
    server.start();
    Client first;
    REQUIRE(first.connect(server.port(), "/ws") == http::status::switching_protocols);
    {
        Client second;
        REQUIRE(second.connect(server.port(), "/ws") == http::status::service_unavailable);
    }
    first.ws.close(websocket::close_code::normal);
    REQUIRE(wait_for([&] { return events.closed == 1; }));
    Client third;
    REQUIRE(third.connect(server.port(), "/ws") == http::status::switching_protocols);
}

TEST_CASE("App WebSocket: an oversized message closes with 1009, on_close once") {
    Events events;
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = events.echo_handler(),
                                                   .options = {.max_message_bytes = 100}});
    server.start();
    Client client;
    REQUIRE(client.connect(server.port(), "/ws") == http::status::switching_protocols);
    client.send(std::string(100, 'a'));
    REQUIRE_EQ(client.read().size(), 100u);
    client.send(std::string(101, 'a'));
    REQUIRE_EQ(client.read_close_code(), 1009);
    REQUIRE(wait_for([&] { return events.closed == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE_EQ(events.closed.load(), 1);
}

TEST_CASE("App WebSocket: send queue overflow refuses the message and closes with 1008") {
    std::vector<bool> results;
    std::atomic<int> closed{0};
    AppWsServer server;
    server.state->websocket_routes.register_route({
        .path = "/ws",
        .handler = {
            .on_message = [&](const WebSocketConnectionPtr& c, std::string, bool) -> net::awaitable<void> {
                // Back to back on the strand: the writer has not started yet.
                results.push_back(c->send_text(std::string(600, 'x')));
                results.push_back(c->send_text(std::string(600, 'y')));  // 1200 > 1000
                results.push_back(c->is_open());
                results.push_back(c->send_text("z"));  // closing: refused
                co_return;
            },
            .on_close = [&](const WebSocketConnectionPtr&, boost::system::error_code) { ++closed; },
        },
        .options = {.max_queued_bytes = 1000},
    });
    server.start();
    Client client;
    REQUIRE(client.connect(server.port(), "/ws") == http::status::switching_protocols);
    client.send("go");
    REQUIRE_EQ(client.read(), std::string(600, 'x'));  // queued before the overflow: still written
    REQUIRE_EQ(client.read_close_code(), 1008);
    REQUIRE(wait_for([&] { return closed == 1; }));
    REQUIRE(results == std::vector<bool>({true, false, false, false}));
}

TEST_CASE("App WebSocket: server close() writes the queue, then the close frame; on_close once") {
    Events events;
    auto handler = events.echo_handler();
    handler.on_message = [](const WebSocketConnectionPtr& c, std::string msg, bool) -> net::awaitable<void> {
        c->send_text("bye " + msg);
        c->close(websocket::close_code::normal, "done");
        c->close(websocket::close_code::internal_error, "ignored: second close");
        co_return;
    };
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = handler});
    server.start();
    Client client;
    REQUIRE(client.connect(server.port(), "/ws") == http::status::switching_protocols);
    client.send("x");
    REQUIRE_EQ(client.read(), std::string("bye x"));
    REQUIRE_EQ(client.read_close_code(), 1000);
    REQUIRE_EQ(std::string(client.ws.reason().reason), std::string("done"));
    REQUIRE(wait_for([&] { return events.closed == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    REQUIRE_EQ(events.closed.load(), 1);
    REQUIRE(events.close_codes.at(0) == websocket::error::closed);
    auto conn = events.connection(0);
    REQUIRE(!conn->is_open());
    REQUIRE(!conn->send_text("late"));  // after the end: refused, no crash
}

TEST_CASE("App WebSocket: shutdown sends 1001 to every open socket, on_close once with operation_aborted") {
    auto server = std::make_unique<AppWsServer>();
    Events events;
    server->state->websocket_routes.register_route({.path = "/ws", .handler = events.echo_handler()});
    server->start();
    std::vector<std::unique_ptr<Client>> clients;
    for (int i = 0; i < 3; ++i) {
        clients.push_back(std::make_unique<Client>());
        REQUIRE(clients.back()->connect(server->port(), "/ws") == http::status::switching_protocols);
    }
    REQUIRE(wait_for([&] { return events.opened == 3; }));
    server->state->shutdown.initiate_shutdown();
    for (auto& c : clients) REQUIRE_EQ(c->read_close_code(), 1001);
    // Polite close: the connections drain without force_close_remaining().
    REQUIRE(wait_for([&] { return server->state->shutdown.active_count() == 0; }));
    REQUIRE_EQ(events.closed.load(), 3);
    for (const auto& ec : events.close_codes) REQUIRE(ec == net::error::operation_aborted);
    server.reset();
    REQUIRE_EQ(events.closed.load(), 3);
}

TEST_CASE("App WebSocket: force-close at shutdown with sockets open (client never answers)") {
    Events events;
    std::vector<std::unique_ptr<Client>> clients;
    {
        AppWsServer server;
        server.state->websocket_routes.register_route({.path = "/ws", .handler = events.echo_handler()});
        server.start();
        for (int i = 0; i < 3; ++i) {
            clients.push_back(std::make_unique<Client>());
            REQUIRE(clients.back()->connect(server.port(), "/ws") == http::status::switching_protocols);
        }
        REQUIRE(wait_for([&] { return events.opened == 3; }));
        // The destructor shuts down and force-closes at once; the clients
        // never read, so no close handshake completes.
    }
    REQUIRE_EQ(events.closed.load(), 3);
}

TEST_CASE("App WebSocket: async_wait_drained completes when the queue is written, throws after the end") {
    Events events;
    std::atomic<int> drained{0};
    std::atomic<int> aborted{0};
    auto handler = events.echo_handler();
    handler.on_message = [&](const WebSocketConnectionPtr& c, std::string, bool) -> net::awaitable<void> {
        for (int i = 0; i < 20; ++i) c->send_text(std::string(10000, 'x'));
        co_await c->async_wait_drained(0);
        if (c->queued_bytes() == 0) ++drained;
        c->send_text("done");
    };
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = handler});
    server.start();
    Client client;
    REQUIRE(client.connect(server.port(), "/ws") == http::status::switching_protocols);
    client.send("go");
    for (int i = 0; i < 20; ++i) REQUIRE_EQ(client.read().size(), 10000u);
    REQUIRE_EQ(client.read(), std::string("done"));
    REQUIRE_EQ(drained.load(), 1);
    client.ws.close(websocket::close_code::normal);
    REQUIRE(wait_for([&] { return events.closed == 1; }));
    // After the end the wait throws.
    auto conn = events.connection(0);
    net::io_context ioc;
    net::co_spawn(ioc, conn->async_wait_drained(0), [&](std::exception_ptr e) { if (e) ++aborted; });
    ioc.run();
    REQUIRE_EQ(aborted.load(), 1);
}

TEST_CASE("App WebSocket: a handler waiting for a client that writes but never reads cannot hang the connection") {
    // Both directions blocked: the handler waits for its replies to drain
    // (so nothing is read), the client writes without reading (so nothing
    // drains). The idle timeout must end it.
    Events events;
    auto handler = events.echo_handler();
    handler.on_message = [](const WebSocketConnectionPtr& c, std::string, bool) -> net::awaitable<void> {
        for (int i = 0; i < 64; ++i) c->send_text(std::string(64 * 1024, 'r'));
        co_await c->async_wait_drained(0);  // throws once the connection ended
    };
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = handler,
                                                   .options = {.idle_timeout = std::chrono::seconds(1)}});
    server.start();
    Client client;
    REQUIRE(client.connect(server.port(), "/ws") == http::status::switching_protocols);
    std::thread writer([&] {
        boost::system::error_code ec;
        const std::string chunk(64 * 1024, 'w');
        client.ws.text(true);
        while (!ec) client.ws.write(net::buffer(chunk), ec);  // blocks once the buffers are full
    });
    REQUIRE(wait_for([&] { return events.closed == 1; }));
    writer.join();  // the server closed the socket: the blocked write fails
}

TEST_CASE("App WebSocket: send_text from foreign threads keeps each thread's order") {
    Events events;
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = events.echo_handler()});
    server.start();
    Client client;
    REQUIRE(client.connect(server.port(), "/ws") == http::status::switching_protocols);
    REQUIRE(wait_for([&] { return events.opened == 1; }));
    auto conn = events.connection(0);
    std::vector<std::thread> senders;
    for (int t = 0; t < 4; ++t) {
        senders.emplace_back([conn, t] {
            for (int i = 0; i < 250; ++i) conn->send_text(std::to_string(t) + ":" + std::to_string(i));
        });
    }
    for (auto& s : senders) s.join();
    std::vector<int> next(4, 0);
    for (int i = 0; i < 1000; ++i) {
        const std::string m = client.read();
        const int t = m[0] - '0';
        REQUIRE_EQ(m.substr(2), std::to_string(next[static_cast<std::size_t>(t)]++));
    }
    // A sender racing the close must not crash (run under ASan).
    std::thread racer([conn] { for (int i = 0; i < 2000; ++i) conn->send_text("r"); });
    client.ws.close(websocket::close_code::normal);
    racer.join();
    REQUIRE(wait_for([&] { return events.closed == 1; }));
}

TEST_CASE("App WebSocket: unregistered upgrade paths and /mcp still go to MCP, with its auth") {
    Events events;
    AppWsServer server;
    server.state->websocket_routes.register_route({.path = "/ws", .handler = events.echo_handler()});
    enable_mcp_auth(*server.state, McpAuthConfig{.validate_token = [](std::string_view t) { return t == "ok"; }});
    server.start();
    {
        Client c;  // MCP WebSocket at /mcp needs the bearer token
        REQUIRE(c.connect(server.port(), "/mcp") == http::status::unauthorized);
    }
    {
        Client c;  // as does any other unregistered upgrade path (unchanged)
        REQUIRE(c.connect(server.port(), "/elsewhere") == http::status::unauthorized);
    }
    {
        Client c;  // the app route does not
        REQUIRE(c.connect(server.port(), "/ws") == http::status::switching_protocols);
    }
    {
        Client c;
        c.ws.set_option(websocket::stream_base::decorator(
            [](websocket::request_type& req) { req.set(http::field::authorization, "Bearer ok"); }));
        REQUIRE(c.connect(server.port(), "/elsewhere") == http::status::switching_protocols);
        REQUIRE(wait_for([&] { return server.state->sessions.active_session_count() == 1; }));
        c.send(R"({"jsonrpc":"2.0","id":1,"method":"ping"})");
        REQUIRE(json::parse(c.read())["id"] == 1);
    }
}

TEST_CASE("App WebSocket: works over TLS") {
    Events events;
    std::atomic<bool> saw_tls{false};
    auto handler = events.echo_handler();
    handler.on_open = [&](const WebSocketConnectionPtr& c) { saw_tls = c->tls(); };
    AppWsServer server(true);
    server.state->websocket_routes.register_route({.path = "/ws", .handler = handler});
    server.start();

    net::io_context cioc;
    ssl::context cctx(ssl::context::tls_client);
    cctx.set_verify_mode(ssl::verify_none);
    websocket::stream<beast::ssl_stream<beast::tcp_stream>> ws(cioc, cctx);
    beast::get_lowest_layer(ws).connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), server.port()});
    ws.next_layer().handshake(ssl::stream_base::client);
    ws.handshake("127.0.0.1", "/ws");
    ws.text(true);
    ws.write(net::buffer(std::string("secure")));
    beast::flat_buffer buffer;
    ws.read(buffer);
    REQUIRE_EQ(beast::buffers_to_string(buffer.data()), std::string("secure"));
    REQUIRE(saw_tls.load());
    ws.close(websocket::close_code::normal);
}

TEST_CASE("ShutdownCoordinator: on_shutdown_start runs once at initiate_shutdown, not after unregister") {
    net::io_context ioc;
    ShutdownCoordinator coordinator;
    int started_a = 0, started_b = 0, forced = 0;
    const auto a = coordinator.register_session([&] { ++forced; }, ioc.get_executor(), [&] { ++started_a; });
    const auto b = coordinator.register_session([&] { ++forced; }, ioc.get_executor(), [&] { ++started_b; });
    coordinator.initiate_shutdown();
    coordinator.unregister_session(b);  // before its callback ran: skipped
    coordinator.initiate_shutdown();    // second call: nothing new
    ioc.run();
    REQUIRE_EQ(started_a, 1);
    REQUIRE_EQ(started_b, 0);
    REQUIRE_EQ(forced, 0);
    coordinator.unregister_session(a);
}

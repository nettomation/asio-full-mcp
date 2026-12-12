// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "http_response.hpp"
#include "http_routes.hpp"

#include <boost/beast/websocket.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// ============================================================================
// Application WebSocket endpoints registered by plugins
//
// Besides MCP over WebSocket (an upgrade of /mcp), a plugin can serve its
// own WebSocket endpoints, e.g. live dashboards or device control panels in
// a browser:
//
//   state.websocket_routes.register_route({
//       .path = "/ws/echo",
//       .handler = {.on_message = [](const WebSocketConnectionPtr& conn, std::string msg, bool)
//                       -> net::awaitable<void> { conn->send_text(std::move(msg)); co_return; }},
//   });
//
// An upgrade request whose path (without the query string) equals a
// registered path is handled here, before the MCP bearer-token check and the
// MCP session limits; upgrades of every other path keep going to the MCP
// WebSocket transport. The Host/Origin allowlist (host_validation.hpp) still
// applies first. Paths are exact; "/mcp" is reserved. Routes are registered
// at startup and only read afterwards. Works on plain and TLS listeners.
// ============================================================================

namespace asio_full_mcp_websocket = boost::beast::websocket;

struct WebSocketOptions {
    // Largest incoming message; a bigger one closes the connection with 1009
    // (message too big).
    std::size_t max_message_bytes = 1024 * 1024;
    // Outgoing bytes queued but not yet written. A send_text()/send_binary()
    // beyond it returns false and closes the connection with 1008 (policy
    // violation): a client that stops reading must not grow server memory.
    std::size_t max_queued_bytes = 8 * 1024 * 1024;
    // Upgrade handshake and close handshake limit.
    std::chrono::seconds handshake_timeout{10};
    // Nothing received (not even a pong) for this long -> the connection is
    // dropped. 0 = no idle limit.
    std::chrono::seconds idle_timeout{60};
    // With an idle limit: the server pings at half of it, so a healthy but
    // quiet client answers with a pong and stays connected.
    bool keep_alive_pings = true;
    // A browser sends Origin on every WebSocket upgrade, and browsers let any
    // web page open a WebSocket to any site (cookies included). When true, an
    // upgrade whose Origin is present and does not name the Host the request
    // was sent to (scheme default ports ignored) gets 403 before the
    // handshake. Requests without Origin (non-browser clients) pass.
    bool require_same_origin = true;
    // Open connections of this route; more upgrades get 503 before the
    // handshake. 0 = no limit.
    std::size_t max_connections = 64;
};

// One open application WebSocket. Owned by the library while open; the
// application may keep the shared_ptr and call
// the send/close functions from any thread, also after the connection ended
// (they then return false / do nothing).
class WebSocketConnection {
public:
    virtual ~WebSocketConnection() = default;

    // Process-unique id (never 0).
    virtual std::uint64_t id() const noexcept = 0;
    // The upgrade request (headers incl. Cookie, target).
    virtual const http::request<http::string_body>& upgrade_request() const noexcept = 0;
    virtual net::ip::address peer() const noexcept = 0;  // TCP peer of this hop (a proxy, if any)
    virtual bool tls() const noexcept = 0;               // this hop is TLS
    virtual std::string_view path() const noexcept = 0;  // request path without query, raw
    virtual const QueryParams& query() const noexcept = 0;
    // The connection's strand: the handler callbacks run on it. Post work
    // here to touch per-connection state without a lock.
    virtual net::any_io_executor executor() const noexcept = 0;

    // Thread-safe, non-blocking. Queues one message; messages are written in
    // the order they were queued, one at a time. Returns false when the
    // connection is closing or closed, or when the message would exceed
    // WebSocketOptions::max_queued_bytes (the connection is then closed with
    // 1008).
    virtual bool send_text(std::string message) = 0;
    virtual bool send_binary(std::string message) = 0;
    // Bytes queued and not yet written.
    virtual std::size_t queued_bytes() const noexcept = 0;
    // Completes when queued_bytes() <= `below` (at once if it already is);
    // throws boost::system::system_error (operation_aborted) once the
    // connection has ended. For producers that want to pace themselves
    // instead of hitting max_queued_bytes.
    virtual net::awaitable<void> async_wait_drained(std::size_t below = 0) = 0;
    // Thread-safe, idempotent. Writes what is already queued, then the close
    // frame; later sends return false.
    virtual void close(beast::websocket::close_code code = beast::websocket::close_code::normal,
                       std::string reason = {}) = 0;
    // False once close() was called or the connection ended.
    virtual bool is_open() const noexcept = 0;

    // Application data (e.g. the signed-in user). Not synchronised: set it in
    // on_open, read it afterwards.
    std::shared_ptr<void> user_data;
};
using WebSocketConnectionPtr = std::shared_ptr<WebSocketConnection>;

struct WebSocketHandler {
    // Before the handshake, with the upgrade request. nullopt accepts; a
    // response rejects the upgrade with it (e.g. 401/403) and closes the
    // connection. Unset = accept everybody.
    std::function<net::awaitable<std::optional<HttpResponse>>(const HttpRouteRequest&)> authorize = {};
    // After the handshake, before the first message is read.
    std::function<void(const WebSocketConnectionPtr&)> on_open = {};
    // One complete message (is_text: text or binary frame). Messages of one
    // connection are delivered one at a time and in order: the next one is
    // read when the returned awaitable has completed. An exception closes
    // the connection with 1011. Unset = incoming messages are discarded.
    // Sending never waits (it only queues), so a handler that sends cannot
    // stall the connection. A handler that waits for the client (e.g.
    // co_await async_wait_drained() while the client is busy writing and
    // not reading) pauses reading; WebSocketOptions::idle_timeout bounds
    // such a stall: the connection is dropped, not stuck.
    std::function<net::awaitable<void>(const WebSocketConnectionPtr&, std::string message, bool is_text)>
        on_message = {};
    // Exactly once per opened connection, after the last on_message. `ec`
    // says why: websocket::error::closed after a close handshake (either
    // side started it), net::error::operation_aborted when the server shuts
    // down, otherwise the transport error (timeout, reset, too big).
    std::function<void(const WebSocketConnectionPtr&, boost::system::error_code ec)> on_close = {};
};

struct WebSocketRouteDefinition {
    std::string path;  // exact ("/ws", "/ws/live"); "/mcp" is reserved
    WebSocketHandler handler;
    WebSocketOptions options = {};
};

// A registered route as the transport sees it.
struct WebSocketRoute {
    WebSocketRouteDefinition definition;
    std::atomic<std::size_t> open_connections{0};
};

class WebSocketRouteRegistry {
public:
    // Registering a path twice replaces the earlier route. Throws
    // std::invalid_argument for "/mcp", paths not starting with "/" and paths
    // containing "?" or "*".
    void register_route(WebSocketRouteDefinition def) {
        const auto& p = def.path;
        if (p.empty() || p.front() != '/' || p == "/mcp" || p.find_first_of("?*") != std::string::npos) {
            throw std::invalid_argument("invalid WebSocket route path: " + p);
        }
        auto route = std::make_shared<WebSocketRoute>();
        route->definition = std::move(def);
        routes_[route->definition.path] = std::move(route);
    }

    // The route for a request path (without query string), or nullptr.
    std::shared_ptr<WebSocketRoute> match(std::string_view path) const {
        auto it = routes_.find(std::string(path));
        return it == routes_.end() ? nullptr : it->second;
    }

    std::vector<std::string> paths() const {
        std::vector<std::string> out;
        for (const auto& [path, route] : routes_) out.push_back(path);
        return out;
    }

private:
    std::map<std::string, std::shared_ptr<WebSocketRoute>> routes_;
};

// True when `origin` (an Origin header value, "https://example.com:8443")
// names the same host and port as `host` (a Host header value). Ports equal
// to the scheme's default (80 http, 443 https) count as absent. Case-
// insensitive; "null" and malformed origins never match.
bool websocket_same_origin(std::string_view origin, std::string_view host);

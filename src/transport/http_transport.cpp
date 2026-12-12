// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "http_transport.hpp"
#include "app_ws_transport.hpp"
#include "asio_full_mcp/env.hpp"
#include "host_validation.hpp"
#include "http_mcp_endpoint.hpp"
#include "http_request_metadata.hpp"
#include "http_stream.hpp"
#include "asio_full_mcp/mcp_auth.hpp"
#include "protocol_version.hpp"
#include "trusted_proxy.hpp"
#include "ws_transport.hpp"

#include <boost/beast/websocket.hpp>

// ============================================================================
// Router: reads the requests of one connection one by one and hands each to
// a handler. Start reading here; the /mcp handlers are in
// http_mcp_endpoint.cpp, connections and TLS in http_listener.cpp.
// ============================================================================

template <typename AsyncStream>
static std::optional<HttpResponse> host_check_failure(AsyncStream& stream,
                                                      const http::request<http::string_body>& req,
                                                      const McpServerState& state);
template <typename AsyncStream>
static net::awaitable<void> reject_forwarded_plain_http(AsyncStream& stream,
                                                        const http::request<http::string_body>& req);
template <typename AsyncStream>
static bool forwarded_plain_http(AsyncStream& stream, const http::request<http::string_body>& req);
template <typename AsyncStream>
static net::awaitable<bool> serve_http_route(AsyncStream& stream, const http::request<http::string_body>& req,
                                             std::string_view path, const McpServerState& state,
                                             bool can_keep_alive);
template <typename AsyncStream>
static net::awaitable<bool> send_route_response(AsyncStream& stream, const http::request<http::string_body>& req,
                                                HttpResponse res);
static net::awaitable<void> handle_websocket_upgrade(PlainHttpStream& stream, http::request<http::string_body> req,
                                                     McpServerState& state, std::string session_id);
static net::awaitable<void> handle_websocket_upgrade(TlsHttpStream& stream, http::request<http::string_body> req,
                                                     McpServerState& state, std::string session_id);

template <typename AsyncStream>
net::awaitable<bool> run_http_protocol_loop(
    AsyncStream& stream,
    beast::flat_buffer& buffer,
    McpServerState& state,
    const std::function<void()>& before_handoff
) {
    // Deadline for receiving the next request (also the keep-alive idle
    // limit), so silent or slow peers cannot hold a connection forever.
    // Cleared once a request is in: tool calls and SSE streams may run long.
    static const auto kReadTimeout = std::chrono::seconds(env_long("MCP_READ_TIMEOUT_SECONDS", 60, 1));
    static const bool kWebSocketDisabled = env_flag("MCP_DISABLE_WEBSOCKET");

    bool keep_open = true;
    while (keep_open && !state.shutdown.is_shutting_down()) {
        http::request<http::string_body> req;
        beast::get_lowest_layer(stream).expires_after(kReadTimeout);
        co_await http::async_read(stream, buffer, req, net::use_awaitable);
        beast::get_lowest_layer(stream).expires_never();

        // DNS-rebinding protection: Host (and Origin, if sent) must name an
        // allowed host before anything else looks at the request.
        if (auto rejection = host_check_failure(stream, req, state)) {
            co_await send_response(stream, std::move(*rejection));
            break;
        }

        if (forwarded_plain_http(stream, req)) {
            co_await reject_forwarded_plain_http(stream, req);
            break;
        }

        const bool keep_alive = req.keep_alive() && !state.shutdown.is_shutting_down();
        const std::string_view target = req.target();
        const std::string_view path = target.substr(0, target.find('?'));  // "/?utm=x" -> "/"
        const bool is_upgrade = beast::websocket::is_upgrade(req);

        // Application WebSocket endpoints (websocket_routes.hpp) have their
        // own checks (same origin, limit, authorize) instead of the MCP
        // bearer token and session admission below.
        if (is_upgrade) {
            if (auto ws_route = state.websocket_routes.match(path)) {
                if (co_await serve_app_websocket(stream, req, state, std::move(ws_route), path, before_handoff)) {
                    co_return true;
                }
                break;
            }
        }

        // With enable_mcp_auth(), /mcp and WebSocket upgrades need a valid
        // bearer token; otherwise 401 + WWW-Authenticate starts the client's
        // OAuth sign-in. Plugin pages stay public.
        if ((path == "/mcp" || is_upgrade) && !mcp_request_authorized(state, req)) {
            keep_open = co_await send_response(stream, make_mcp_unauthorized_response(
                state, req, peer_address(stream), kIsTlsStream<AsyncStream>, keep_alive && !is_upgrade));
            continue;
        }

        // A WebSocket upgrade hands the connection to the WebSocket transport
        // for good. It is admitted like an HTTP `initialize` (session cap, rate
        // limit). MCP_DISABLE_WEBSOCKET=1 turns the transport off.
        if (is_upgrade) {
            if (kWebSocketDisabled) {
                co_await send_response(stream, text_response(req.version(), http::status::not_found,
                    "WebSocket transport is disabled. Use Streamable HTTP at /mcp.", false));
                break;
            }
            std::string ws_session = co_await admit_new_session(stream, req, state, std::string(kDefaultProtocolVersion), json::object());
            if (ws_session.empty()) break;
            before_handoff();
            co_await handle_websocket_upgrade(stream, std::move(req), state, std::move(ws_session));
            co_return true;
        }

        if (path != "/mcp") {
            // Pages registered by plugins (e.g. a front page at "/"), or 404.
            keep_open = co_await serve_http_route(stream, req, path, state, keep_alive);
            continue;
        }
        // After initialize, clients name the agreed revision in a header
        // (spec 2025-06-18+); 2026-07-28 clients send it on every request.
        // One we don't speak gets 400 + UnsupportedProtocolVersionError, which
        // a dual-era client recognizes as "modern server, retry with one of
        // data.supported". Not checked on initialize itself, where the
        // version is still being negotiated.
        const auto version = req.find(kProtocolVersionHeader);
        if (version != req.end() && std::string_view(version->value()) != kModernProtocolVersion &&
            !is_supported_protocol_version(version->value()) && !is_initialize(req)) {
            auto res = json_response(req.version(), http::status::bad_request, unsupported_protocol_version_error(
                rpc_id_or_null(json::parse(req.body(), nullptr, false)), std::string(version->value()).substr(0, 40)));
            res.keep_alive(keep_alive);
            keep_open = co_await send_response(stream, std::move(res));
            continue;
        }
        // 2026-07-28 has no GET stream and no sessions to DELETE: POST only
        // (spec streamable-http, "Earlier Streamable HTTP Revisions").
        if (version != req.end() && std::string_view(version->value()) == kModernProtocolVersion && req.method() != http::verb::post) {
            auto res = method_not_allowed(req.version(), "POST",
                                          "Method not allowed. Protocol version 2026-07-28 uses POST /mcp only.");
            res.keep_alive(keep_alive);
            keep_open = co_await send_response(stream, std::move(res));
            continue;
        }
        switch (req.method()) {
        case http::verb::post:
            keep_open = co_await handle_mcp_post(stream, req, state, keep_alive);
            break;
        case http::verb::get: {  // long-lived SSE stream of server notifications
            auto session = req.find(kMcpSessionHeader);
            co_await handle_notification_stream(stream, req.version(), state,
                                                session == req.end() ? std::string() : std::string(session->value()));
            keep_open = false;
            break;
        }
        case http::verb::delete_:
            keep_open = co_await handle_mcp_delete(stream, req, state, keep_alive);
            break;
        default: {
            auto res = method_not_allowed(req.version(), "GET, POST, DELETE",
                                          "Method not allowed. Use GET, POST, or DELETE /mcp");
            res.keep_alive(false);
            keep_open = co_await send_response(stream, std::move(res));
        }
        }
    }
    co_return false;
}

// ============================================================================
// DNS-rebinding protection (host_validation.hpp)
// ============================================================================

// The 400/403 for a request whose Host/Origin is not allowed, or nullopt.
// /mcp (and WebSocket upgrades there) gets a JSON-RPC error body like the
// other HTTP-level errors of the endpoint, every other path plain text.
// The connection is closed after it.
template <typename AsyncStream>
static std::optional<HttpResponse> host_check_failure(AsyncStream& stream,
                                                      const http::request<http::string_body>& req,
                                                      const McpServerState& state) {
    using host_validation::Verdict;
    const auto peer = peer_address(stream);
    const auto result = host_validation::check_host_and_origin(state.host_validation, req, from_trusted_proxy(peer));
    if (result.verdict == Verdict::allowed) return std::nullopt;
    if (result.verdict != Verdict::missing_host) host_validation::log_rejection_once(result, peer.to_string());

    const auto status = result.verdict == Verdict::missing_host ? http::status::bad_request : http::status::forbidden;
    const std::string message = result.verdict == Verdict::missing_host   ? "Missing Host header"
                                : result.verdict == Verdict::host_not_allowed ? "Host not allowed"
                                                                          : "Origin not allowed";
    const std::string_view target = req.target();
    if (target.substr(0, target.find('?')) == "/mcp") {
        return mcp_error_response(req.version(), status, false, message);
    }
    return text_response(req.version(), status, message, false);
}

// ============================================================================
// Plain HTTP behind a trusted proxy
// ============================================================================

// True when a trusted local proxy (see trusted_proxy.hpp) says the client
// reached it over plain HTTP.
template <typename AsyncStream>
static bool forwarded_plain_http(AsyncStream& stream, const http::request<http::string_body>& req) {
    const auto peer = peer_address(stream);
    return from_trusted_proxy(peer) && !client_used_https(peer, req, true);
}

// https:// URL for the host the client used (client_host) + same target.
static std::string https_location(const net::ip::address& peer, const http::request<http::string_body>& req) {
    std::string_view target = req.target();
    if (target.empty() || target.front() != '/') target = "/";
    return "https://" + safe_host(client_host(peer, req), "YOUR-SERVER-ADDRESS") + std::string(target);
}

// Behind a trusted local proxy/tunnel the public leg may have been plain HTTP
// even though this hop is TLS. Never serve the site (or accept credentials)
// over it: redirect reads to https://, refuse everything else.
template <typename AsyncStream>
static net::awaitable<void> reject_forwarded_plain_http(AsyncStream& stream,
                                                        const http::request<http::string_body>& req) {
    const bool is_read = req.method() == http::verb::get || req.method() == http::verb::head;
    if (is_read) {
        auto res = redirect(req.version(), http::status::moved_permanently, https_location(peer_address(stream), req));
        res.keep_alive(false);
        co_await send_response(stream, std::move(res));
    } else {
        co_await send_response(stream, text_response(req.version(), http::status::forbidden,
                                                     "HTTPS required. Use the https:// address.", false));
    }
}

// ============================================================================
// Pages registered by plugins (anything but /mcp), WebSocket handoff
// ============================================================================

// Serves a non-MCP path: the plugin route registered for it, or a 404 that
// lists the available paths. Returns whether the connection stays open.
template <typename AsyncStream>
static net::awaitable<bool> serve_http_route(AsyncStream& stream, const http::request<http::string_body>& req,
                                             std::string_view path, const McpServerState& state,
                                             bool can_keep_alive) {
    if (const auto route = state.http_routes.match(path)) {
        const std::string_view target = req.target();
        const auto q = target.find('?');
        const QueryParams query(q == std::string_view::npos ? std::string_view{} : target.substr(q + 1));
        auto res = co_await (*route->handler)(HttpRouteRequest{
            .req = req, .peer = peer_address(stream), .tls = kIsTlsStream<AsyncStream>,
            .path = path, .subpath = route->subpath, .query = query});
        res.keep_alive(res.keep_alive() && can_keep_alive);
        co_return co_await send_route_response(stream, req, std::move(res));
    }
    co_return co_await send_route_response(stream, req, endpoint_not_found(req.version(), state.http_routes));
}

// Writes a page response. For HEAD: the GET headers, including the
// Content-Length (computed from the body, or set by a handler that skipped
// reading it, e.g. static files), but no body.
template <typename AsyncStream>
static net::awaitable<bool> send_route_response(AsyncStream& stream, const http::request<http::string_body>& req,
                                                HttpResponse res) {
    if (req.method() != http::verb::head) co_return co_await send_response(stream, std::move(res));
    if (!res.has_content_length()) res.prepare_payload();
    res.body().clear();
    co_await http::async_write(stream, res, net::use_awaitable);
    co_return res.keep_alive();
}

// Overloaded per concrete stream type since run_plain_ws_session/
// run_tls_ws_session take ownership of the stream object itself.
static net::awaitable<void> handle_websocket_upgrade(PlainHttpStream& stream, http::request<http::string_body> req,
                                                     McpServerState& state, std::string session_id) {
    co_await run_plain_ws_session(std::move(stream), std::move(req), state, std::move(session_id));
}

static net::awaitable<void> handle_websocket_upgrade(TlsHttpStream& stream, http::request<http::string_body> req,
                                                     McpServerState& state, std::string session_id) {
    co_await run_tls_ws_session(std::move(stream), std::move(req), state, std::move(session_id));
}

// The two connection types http_listener.cpp creates.
template net::awaitable<bool> run_http_protocol_loop(PlainHttpStream&, beast::flat_buffer&, McpServerState&,
                                                     const std::function<void()>&);
template net::awaitable<bool> run_http_protocol_loop(TlsHttpStream&, beast::flat_buffer&, McpServerState&,
                                                     const std::function<void()>&);

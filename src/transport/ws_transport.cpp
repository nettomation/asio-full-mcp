// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "ws_transport.hpp"
#include "rpc_session.hpp"

namespace websocket = beast::websocket;

// Completes the upgrade handshake and serves the session, shared by plain
// and TLS WebSocket connections: one JSON-RPC message per text frame,
// handled concurrently by run_message_loop(). Responses, progress and
// server notifications are written one frame at a time. Always releases the
// MCP session slot the HTTP transport reserved for this connection.
template <typename NextLayer>
static net::awaitable<void> accept_and_run(
    websocket::stream<NextLayer>& ws,
    const http::request<http::string_body>& upgrade_req,
    McpServerState& state,
    const std::string& session_id
) {
    ws.set_option(websocket::stream_base::decorator(
        [](websocket::response_type& res) { res.set(http::field::server, "Boost.Beast-MCP-WS"); }));
    bool open = false;
    {
        SessionScope scope(state, session_id, [&ws]() {
            beast::error_code ec;
            beast::get_lowest_layer(ws).socket().cancel(ec);
            beast::get_lowest_layer(ws).socket().close(ec);
        }, co_await net::this_coro::executor);
        try {
            co_await ws.async_accept(upgrade_req, net::use_awaitable);
            open = true;
        } catch (const boost::system::system_error& se) {
            if (!is_benign_disconnect(se.code())) {
                std::cerr << "WebSocket handshake error: " << se.code().message() << "\n";
            }
        }
        if (open) {
            auto executor = co_await net::this_coro::executor;
            RpcSink send_text = make_serialized_sink(executor, [&ws](std::string text) -> net::awaitable<void> {
                ws.text(true);
                co_await ws.async_write(net::buffer(text), net::use_awaitable);
            });
            beast::flat_buffer buffer;
            MessageReader read_text = [&ws, &buffer]() -> net::awaitable<std::string> {
                for (;;) {
                    buffer.clear();
                    co_await ws.async_read(buffer, net::use_awaitable);
                    if (ws.got_text()) co_return beast::buffers_to_string(buffer.data());
                    // MCP over WebSocket uses JSON text frames; skip binary ones.
                }
            };
            co_await run_message_loop(scope, state, read_text, send_text, bearer_token_from(upgrade_req),
                                      "WebSocket");
        }
    }
    if (!open) co_return;
    beast::error_code ec;
    co_await ws.async_close(websocket::close_code::normal, net::redirect_error(net::use_awaitable, ec));
}

net::awaitable<void> run_plain_ws_session(
    beast::tcp_stream stream,
    http::request<http::string_body> upgrade_req,
    McpServerState& state,
    std::string session_id
) {
    websocket::stream<beast::tcp_stream> ws(std::move(stream));
    co_await accept_and_run(ws, upgrade_req, state, session_id);
}

net::awaitable<void> run_tls_ws_session(
    beast::ssl_stream<beast::tcp_stream> stream,
    http::request<http::string_body> upgrade_req,
    McpServerState& state,
    std::string session_id
) {
    websocket::stream<beast::ssl_stream<beast::tcp_stream>> ws(std::move(stream));
    co_await accept_and_run(ws, upgrade_req, state, session_id);
}

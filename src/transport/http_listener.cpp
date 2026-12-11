// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "http_transport.hpp"
#include "http_stream.hpp"
#include "rpc_session.hpp"

// ============================================================================
// Connections: plain and TLS session wrappers, accept loop
//
// One coroutine per connection. Each registers with the ShutdownCoordinator so
// SIGTERM can close it, then runs run_http_protocol_loop().
// ============================================================================

// Plaintext HTTP session wrapper
static net::awaitable<void> handle_plain_http_session(tcp::socket socket, McpServerState& state) {
    PlainHttpStream stream(std::move(socket));
    beast::flat_buffer buffer;

    std::size_t conn_id = state.shutdown.register_session([&stream]() {
        beast::error_code ec;
        stream.socket().cancel(ec);
        stream.socket().close(ec);
    }, co_await net::this_coro::executor);

    bool handed_off = false;
    try {
        handed_off = co_await run_http_protocol_loop(stream, buffer, state, [&] {
            state.shutdown.unregister_session(conn_id);  // the WebSocket session registers its own
            conn_id = 0;
        });
    } catch (const beast::system_error& se) {
        if (!is_benign_disconnect(se.code())) std::cerr << "HTTP session error: " << se.code().message() << "\n";
    } catch (const std::exception& e) {
        // Must not escape: the coroutine is detached (exception would vanish)
        // and unregister_session below would be skipped, leaving a callback
        // to this dead frame in the ShutdownCoordinator.
        std::cerr << "HTTP session aborted: " << e.what() << "\n";
    }

    state.shutdown.unregister_session(conn_id);
    if (handed_off) co_return;  // stream was moved into the WebSocket session
    beast::error_code ec;
    stream.socket().shutdown(tcp::socket::shutdown_send, ec);
}

// TLS / HTTPS session wrapper
static net::awaitable<void> handle_tls_http_session(
    tcp::socket socket,
    ssl::context& ssl_ctx,
    McpServerState& state
) {
    TlsHttpStream stream(std::move(socket), ssl_ctx);
    beast::flat_buffer buffer;

    std::size_t conn_id = state.shutdown.register_session([&stream]() {
        beast::error_code ec;
        beast::get_lowest_layer(stream).socket().cancel(ec);
        beast::get_lowest_layer(stream).socket().close(ec);
    }, co_await net::this_coro::executor);

    bool handed_off = false;
    try {
        // A peer that connects but never completes TLS must not hold the socket.
        beast::get_lowest_layer(stream).expires_after(std::chrono::seconds(15));
        co_await stream.async_handshake(ssl::stream_base::server, net::use_awaitable);
        beast::get_lowest_layer(stream).expires_never();
        handed_off = co_await run_http_protocol_loop(stream, buffer, state, [&] {
            state.shutdown.unregister_session(conn_id);  // the WebSocket session registers its own
            conn_id = 0;
        });
        if (!handed_off) {
            beast::error_code shutdown_ec;
            beast::get_lowest_layer(stream).expires_after(std::chrono::seconds(5));  // peer may never answer close_notify
            co_await stream.async_shutdown(net::redirect_error(net::use_awaitable, shutdown_ec));
        }
    } catch (const beast::system_error& se) {
        if (!is_benign_disconnect(se.code())) std::cerr << "HTTPS session error: " << se.code().message() << "\n";
    } catch (const std::exception& e) {
        std::cerr << "HTTPS session aborted: " << e.what() << "\n";  // see plain session
    }

    state.shutdown.unregister_session(conn_id);
    if (handed_off) co_return;  // stream was moved into the WebSocket session
    beast::error_code ec;
    beast::get_lowest_layer(stream).socket().shutdown(tcp::socket::shutdown_send, ec);
}

net::awaitable<void> listen_loop(
    tcp::acceptor& acceptor,
    McpServerState& state,
    ssl::context* ssl_ctx
) {
    auto executor = co_await net::this_coro::executor;

    try {
        while (!state.shutdown.is_shutting_down()) {
            tcp::socket socket = co_await acceptor.async_accept(
                net::make_strand(executor),
                net::use_awaitable
            );

            if (state.shutdown.is_shutting_down()) {
                beast::error_code ec;
                socket.close(ec);
                break;
            }

            auto sock_exec = socket.get_executor();
            if (ssl_ctx) {
                net::co_spawn(
                    sock_exec,
                    handle_tls_http_session(std::move(socket), *ssl_ctx, state),
                    net::detached
                );
            } else {
                net::co_spawn(
                    sock_exec,
                    handle_plain_http_session(std::move(socket), state),
                    net::detached
                );
            }
        }
    } catch (const boost::system::system_error& se) {
        if (se.code() != net::error::operation_aborted) {
            std::cerr << "Acceptor error: " << se.code().message() << "\n";
        }
    }
}

// ============================================================================
// TLS Context Setup
// ============================================================================

ssl::context create_server_ssl_context(
    const std::string& cert_file,
    const std::string& key_file,
    const std::string& client_ca_file
) {
    ssl::context ctx(ssl::context::tls_server);
    ctx.set_options(
        ssl::context::default_workarounds |
        ssl::context::no_sslv2 |
        ssl::context::no_sslv3 |
        ssl::context::no_tlsv1 |
        ssl::context::no_tlsv1_1 |
        ssl::context::single_dh_use
    );

    ctx.use_certificate_chain_file(cert_file);
    ctx.use_private_key_file(key_file, ssl::context::pem);

    if (!client_ca_file.empty()) {
        ctx.load_verify_file(client_ca_file);
        ctx.set_verify_mode(ssl::verify_peer | ssl::verify_fail_if_no_peer_cert);
    }

    return ctx;
}

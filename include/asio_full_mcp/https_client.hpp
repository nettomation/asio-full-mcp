// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

// ============================================================================
// Outbound HTTPS client of the core
//
// One request per fresh, verified TLS connection (SNI + host name check),
// optionally tunnelled through the https_proxy / HTTPS_PROXY forward proxy,
// with a deadline on every network step. Used by plugins that call cloud
// APIs (e.g. a device vendor's cloud API). The OAuth server's CIMD
// fetch (oauth/cimd.hpp) shares the TLS context and describe(), but connects
// itself: it must check the resolved addresses and never uses a proxy.
// ============================================================================

namespace https_client {

// Describes an HTTP CONNECT forward proxy to tunnel outbound HTTPS
// connections through, read from the standard https_proxy/HTTPS_PROXY
// environment variables (checked in that order, lowercase preferred per
// curl/wget convention). Many sandboxed/corporate environments only allow
// direct outbound traffic through such a proxy.
struct ProxyConfig {
    std::string host;
    std::string port;
};

inline std::optional<ProxyConfig> get_https_proxy() {
    const char* proxy_env = std::getenv("https_proxy");
    if (!proxy_env || proxy_env[0] == '\0') {
        proxy_env = std::getenv("HTTPS_PROXY");
    }
    if (!proxy_env || proxy_env[0] == '\0') {
        return std::nullopt;
    }

    std::string url(proxy_env);
    // Strip scheme (e.g. "http://").
    auto scheme_pos = url.find("://");
    if (scheme_pos != std::string::npos) {
        url = url.substr(scheme_pos + 3);
    }
    // Strip any trailing path.
    auto slash_pos = url.find('/');
    if (slash_pos != std::string::npos) {
        url = url.substr(0, slash_pos);
    }
    // Strip any userinfo (user:pass@host:port) - not supported, just drop it.
    auto at_pos = url.find('@');
    if (at_pos != std::string::npos) {
        url = url.substr(at_pos + 1);
    }

    auto colon_pos = url.rfind(':');
    if (colon_pos == std::string::npos) {
        return ProxyConfig{url, "80"};
    }
    return ProxyConfig{url.substr(0, colon_pos), url.substr(colon_pos + 1)};
}

// Establishes a TCP connection to `target_host:target_port`, transparently
// tunneling through an HTTP CONNECT forward proxy if one is configured via
// https_proxy/HTTPS_PROXY. The returned stream's lowest layer is already
// connected and ready for a TLS handshake directly with target_host. The
// caller sets the deadline (see https_exchange).
template <typename AsyncStream>
inline net::awaitable<void> connect_stream(
    AsyncStream& stream,
    std::string_view target_host,
    std::string_view target_port
) {
    auto executor = co_await net::this_coro::executor;
    tcp::resolver resolver(executor);

    auto proxy = get_https_proxy();
    if (!proxy) {
        auto endpoints = co_await resolver.async_resolve(
            target_host, target_port, net::use_awaitable
        );
        co_await beast::get_lowest_layer(stream).async_connect(endpoints, net::use_awaitable);
        co_return;
    }

    // Connect to the proxy itself, then send an HTTP CONNECT request to
    // establish a raw tunnel to the real target; from that point on the
    // underlying TCP stream behaves as if connected directly to the target.
    auto proxy_endpoints = co_await resolver.async_resolve(
        proxy->host, proxy->port, net::use_awaitable
    );
    co_await beast::get_lowest_layer(stream).async_connect(proxy_endpoints, net::use_awaitable);

    std::string target_authority = std::string(target_host) + ":" + std::string(target_port);
    http::request<http::empty_body> connect_req{http::verb::connect, target_authority, 11};
    connect_req.set(http::field::host, target_authority);
    connect_req.prepare_payload();

    co_await http::async_write(beast::get_lowest_layer(stream), connect_req, net::use_awaitable);

    beast::flat_buffer buffer;
    http::response<http::empty_body> connect_res;
    http::response_parser<http::empty_body> parser{std::move(connect_res)};
    parser.skip(true); // CONNECT responses have no body to parse.
    co_await http::async_read(beast::get_lowest_layer(stream), buffer, parser, net::use_awaitable);

    if (parser.get().result_int() < 200 || parser.get().result_int() >= 300) {
        throw std::runtime_error(
            "Proxy CONNECT to " + target_authority + " failed with HTTP " +
            std::to_string(parser.get().result_int())
        );
    }
}

// Client TLS context, built once: loading the system CA store on every call
// is measurable on small single-board computers. Safe to share between streams once set up.
inline ssl::context& client_tls_context() {
    static ssl::context ctx = [] {
        ssl::context c(ssl::context::tls_client);
        c.set_default_verify_paths();
        c.set_verify_mode(ssl::verify_peer);
        return c;
    }();
    return ctx;
}

struct HttpsResponse {
    int status = 0;
    std::string body;
};

// Sends one request to https://host:port over a fresh, verified TLS
// connection (via the https_proxy if configured) and returns the response.
// `timeout` applies to each network step (connect, TLS handshake, write,
// read). Throws on network/TLS errors and timeouts.
template <typename Body>
inline net::awaitable<HttpsResponse> https_exchange(
    std::string_view host,
    std::string_view port,
    http::request<Body> req,
    std::chrono::seconds timeout,
    std::string_view user_agent = "asio-full-mcp/1.0"
) {
    auto executor = co_await net::this_coro::executor;
    beast::ssl_stream<beast::tcp_stream> stream(executor, client_tls_context());
    const std::string host_str(host);

    if (!SSL_set_tlsext_host_name(stream.native_handle(), host_str.c_str())) {
        throw std::runtime_error("failed to set TLS SNI hostname");
    }
    // verify_peer alone accepts any CA-signed certificate; also require it
    // to be issued for this host (prevents MITM with another site's cert).
    stream.set_verify_callback(ssl::host_name_verification(host_str));

    auto& tcp = beast::get_lowest_layer(stream);
    tcp.expires_after(timeout);
    co_await connect_stream(stream, host, port);
    tcp.expires_after(timeout);
    co_await stream.async_handshake(ssl::stream_base::client, net::use_awaitable);

    req.set(http::field::host, host_str);
    req.set(http::field::user_agent, std::string(user_agent));
    req.set(http::field::accept, "application/json");
    req.prepare_payload();

    tcp.expires_after(timeout);
    co_await http::async_write(stream, req, net::use_awaitable);
    beast::flat_buffer buffer;
    http::response<http::string_body> res;
    co_await http::async_read(stream, buffer, res, net::use_awaitable);

    // Best effort: we already have the response.
    tcp.expires_after(std::chrono::seconds(5));
    beast::error_code ec;
    co_await stream.async_shutdown(net::redirect_error(net::use_awaitable, ec));

    co_return HttpsResponse{static_cast<int>(res.result_int()), std::move(res.body())};
}

// Error text for a failed outbound call. Boost's system_error::what() appends
// the source location (server file paths), which tool results shouldn't show.
inline std::string describe(const std::exception& e) {
    if (auto* se = dynamic_cast<const boost::system::system_error*>(&e)) return se->code().message();
    return e.what();
}

} // namespace https_client

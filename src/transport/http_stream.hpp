// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/http_response.hpp"

#include <type_traits>

// ============================================================================
// Connection-stream helpers shared by the HTTP transport files
// (http_transport.cpp, http_mcp_endpoint.cpp, http_sse.hpp,
// http_listener.cpp). Everything is templated over the stream type:
// beast::tcp_stream (plain HTTP) or beast::ssl_stream<beast::tcp_stream>.
// ============================================================================

inline constexpr std::string_view kMcpSessionHeader = "Mcp-Session-Id";

// The two connection types the listener creates.
using PlainHttpStream = beast::tcp_stream;
using TlsHttpStream = beast::ssl_stream<beast::tcp_stream>;

template <typename AsyncStream>
inline constexpr bool kIsTlsStream = !std::is_same_v<std::decay_t<AsyncStream>, PlainHttpStream>;

// TCP peer of this hop (a local proxy/tunnel, if any); unspecified if unknown.
template <typename AsyncStream>
inline net::ip::address peer_address(AsyncStream& stream) {
    boost::system::error_code ec;
    const auto ep = beast::get_lowest_layer(stream).socket().remote_endpoint(ec);
    return ec ? net::ip::address{} : ep.address();
}

// Writes `res` and returns whether the connection stays open.
template <typename AsyncStream>
inline net::awaitable<bool> send_response(AsyncStream& stream, HttpResponse res) {
    res.prepare_payload();
    co_await http::async_write(stream, res, net::use_awaitable);
    co_return res.keep_alive();
}

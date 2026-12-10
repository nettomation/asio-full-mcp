// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/env.hpp"

// ============================================================================
// Running behind a local reverse proxy or tunnel (e.g. Cloudflare Tunnel)
//
// Behind a proxy, the TCP peer is the proxy, not the client; the proxy tells
// us about the client in headers (CF-Connecting-IP, X-Forwarded-For,
// X-Forwarded-Proto, X-Forwarded-Host). Anyone can send such headers, so they
// are believed only when BOTH:
//   - MCP_TRUST_PROXY=1 is set, and
//   - the TCP peer is loopback, i.e. the proxy runs on this machine.
// Otherwise every function here falls back to the connection itself.
// ============================================================================

// MCP_TRUST_PROXY=1. Read once.
inline bool trust_proxy() {
    static const bool trusted = env_flag("MCP_TRUST_PROXY");
    return trusted;
}

// True if forwarded headers from this peer are to be believed.
inline bool from_trusted_proxy(const net::ip::address& peer) {
    return trust_proxy() && peer.is_loopback();
}

namespace trusted_proxy_detail {
inline std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string_view::npos) return "";
    const auto last = s.find_last_not_of(" \t");
    return std::string(s.substr(first, last - first + 1));
}
} // namespace trusted_proxy_detail

// Client identity for rate limiting: the client's IP as reported by a trusted
// proxy (CF-Connecting-IP, else the rightmost X-Forwarded-For entry), else the
// TCP peer address. `trusted` is normally from_trusted_proxy(peer).
inline std::string client_key(const net::ip::address& peer,
                              const http::request<http::string_body>& req,
                              bool trusted) {
    using trusted_proxy_detail::trim;
    if (trusted && peer.is_loopback()) {
        if (auto cf = req.find("CF-Connecting-IP"); cf != req.end()) {
            std::string ip = trim(cf->value());
            if (!ip.empty()) return ip;
        }
        if (auto xff = req.find("X-Forwarded-For"); xff != req.end()) {
            std::string_view v = xff->value();
            // Rightmost entry = address seen by our (trusted) proxy.
            auto comma = v.rfind(',');
            std::string ip = trim(comma == std::string_view::npos ? v : v.substr(comma + 1));
            if (!ip.empty()) return ip;
        }
    }
    return peer.to_string();
}

inline std::string client_key(const net::ip::address& peer, const http::request<http::string_body>& req) {
    return client_key(peer, req, from_trusted_proxy(peer));
}

// Whether the client reached us over HTTPS. Behind a trusted proxy that is
// the public leg: HTTPS unless X-Forwarded-Proto says "http" (tunnels are
// public HTTPS endpoints). Otherwise it is this connection (`tls`).
inline bool client_used_https(const net::ip::address& peer,
                              const http::request<http::string_body>& req, bool tls) {
    if (!from_trusted_proxy(peer)) return tls;
    auto it = req.find("X-Forwarded-Proto");
    return it == req.end() || it->value() != "http";
}

// Host name the client used: X-Forwarded-Host from a trusted proxy, else the
// Host header. Client-controlled either way - pass through safe_host()
// (http_routes.hpp) before building a URL with it.
inline std::string_view client_host(const net::ip::address& peer,
                                    const http::request<http::string_body>& req) {
    if (from_trusted_proxy(peer)) {
        if (auto fh = req.find("X-Forwarded-Host"); fh != req.end() && !fh->value().empty()) {
            return fh->value();
        }
    }
    return req[http::field::host];
}

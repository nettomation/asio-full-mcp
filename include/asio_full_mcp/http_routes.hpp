// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "http_response.hpp"

#include <set>

// ============================================================================
// HTTP routes registered by plugins
//
// Besides the MCP endpoint (/mcp), a plugin can serve its own plain HTTP
// pages - e.g. a plugin's front page at "/". The HTTP transport looks
// the request path up here (query string ignored) and writes the response
// the handler returns, on plain and TLS connections alike. Routes are
// registered by plugins at startup and only read afterwards.
// ============================================================================

// The Host header is client-controlled. For building absolute URLs (redirects,
// addresses shown on pages) accept only a conservative character set; returns
// `fallback` otherwise. Output that goes into HTML must still be escaped.
inline std::string safe_host(std::string_view host, std::string_view fallback) {
    const bool ok = !host.empty() && host.size() <= 255 &&
        std::all_of(host.begin(), host.end(), [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' ||
                   c == ':' || c == '[' || c == ']';
        });
    return std::string(ok ? host : fallback);
}

// What a route handler gets to see about the request.
struct HttpRouteRequest {
    const http::request<http::string_body>& req;
    net::ip::address peer;  // TCP peer of this hop (a local proxy/tunnel, if any)
    bool tls = false;       // this hop is TLS
};

// Returns the complete response; the transport sets nothing but keep-alive
// (it can only turn keep-alive off) and Content-Length.
using HttpRouteHandler =
    std::function<net::awaitable<HttpResponse>(const HttpRouteRequest&)>;

// A route serving fixed content (an icon, a stylesheet) for GET and HEAD,
// cacheable for a day.
inline HttpRouteHandler static_content_route(std::string content_type, std::string body) {
    return [content_type = std::move(content_type), body = std::move(body)](const HttpRouteRequest& r)
               -> net::awaitable<HttpResponse> {
        if (r.req.method() != http::verb::get && r.req.method() != http::verb::head) {
            co_return method_not_allowed(r.req.version(), "GET, HEAD", "");
        }
        auto res = text_response(r.req.version(), http::status::ok, body, std::nullopt, content_type);
        res.set(http::field::cache_control, "public, max-age=86400");
        res.set("X-Content-Type-Options", "nosniff");
        co_return res;
    };
}

struct HttpRouteDefinition {
    std::string path;          // exact match, e.g. "/" or "/status"; "/mcp" is reserved
    HttpRouteHandler handler;
    bool listed = true;        // false keeps the path out of the 404 answer's
                               // list of endpoints (e.g. the local-only /stats)
};

class HttpRouteRegistry {
public:
    // Registering a path twice replaces the earlier handler.
    void register_route(HttpRouteDefinition def) {
        if (def.path.empty() || def.path.front() != '/' || def.path == "/mcp") {
            throw std::invalid_argument("invalid HTTP route path: " + def.path);
        }
        if (def.listed) unlisted_.erase(def.path); else unlisted_.insert(def.path);
        routes_[std::move(def.path)] = std::move(def.handler);
    }

    const HttpRouteHandler* find(std::string_view path) const {
        auto it = routes_.find(std::string(path));
        return it == routes_.end() ? nullptr : &it->second;
    }

    std::vector<std::string> paths() const {
        std::vector<std::string> out;
        for (const auto& [path, handler] : routes_) {
            if (!unlisted_.contains(path)) out.push_back(path);
        }
        return out;
    }

private:
    std::map<std::string, HttpRouteHandler> routes_;
    std::set<std::string> unlisted_;
};

// 404 for a path nobody serves; lists /mcp and the listed routes.
inline HttpResponse endpoint_not_found(unsigned int version, const HttpRouteRegistry& routes) {
    std::string paths = "/mcp";
    for (const auto& p : routes.paths()) paths += ", " + p;
    return text_response(version, http::status::not_found, "Endpoint not found. Available: " + paths, false);
}

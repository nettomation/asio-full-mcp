// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "http_response.hpp"

#include <optional>
#include <set>

// ============================================================================
// HTTP routes registered by plugins
//
// Besides the MCP endpoint (/mcp), a plugin can serve its own plain HTTP
// pages - e.g. a plugin's front page at "/". The HTTP transport looks
// the request path (without the query string) up here and writes the
// response the handler returns, on plain and TLS connections alike. Routes
// are registered by plugins at startup and only read afterwards.
//
// A path is either exact ("/status") or a prefix ending in "/*": "/api/*"
// serves "/api" and everything below "/api/". An exact route wins over a
// prefix, and among prefixes the longest wins; "/*" is a catch-all for
// whatever nothing else serves. "/mcp" is never handed to a route.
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

// Query parameters of a request ("?a=1&b=x+y&a=2"), percent-decoded, "+"
// as space, in request order. A parameter without "=" has an empty value;
// a malformed escape ("%zz", a trailing "%") is kept literally.
class QueryParams {
public:
    QueryParams() = default;
    // `query` is the part after "?", without the "?".
    explicit QueryParams(std::string_view query) {
        while (!query.empty()) {
            const auto amp = query.find('&');
            const std::string_view item = query.substr(0, amp);
            query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
            if (item.empty()) continue;
            const auto eq = item.find('=');
            params_.emplace_back(decode(item.substr(0, eq)),
                                 eq == std::string_view::npos ? std::string{} : decode(item.substr(eq + 1)));
        }
    }

    // The first value of `name`, if present.
    std::optional<std::string> get(std::string_view name) const {
        for (const auto& [k, v] : params_) if (k == name) return v;
        return std::nullopt;
    }
    // Every value of `name`, in request order.
    std::vector<std::string> all(std::string_view name) const {
        std::vector<std::string> out;
        for (const auto& [k, v] : params_) if (k == name) out.push_back(v);
        return out;
    }
    bool contains(std::string_view name) const { return get(name).has_value(); }
    bool empty() const { return params_.empty(); }
    // All (name, value) pairs in request order.
    const std::vector<std::pair<std::string, std::string>>& items() const { return params_; }

    static std::string decode(std::string_view s) {
        auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        std::string out;
        out.reserve(s.size());
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '+') {
                out += ' ';
            } else if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
                out += static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2]));
                i += 2;
            } else {
                out += s[i];
            }
        }
        return out;
    }

private:
    std::vector<std::pair<std::string, std::string>> params_;
};

inline const QueryParams& no_query_params() {
    static const QueryParams empty;
    return empty;
}

// What a route handler gets to see about the request.
struct HttpRouteRequest {
    const http::request<http::string_body>& req;
    net::ip::address peer;  // TCP peer of this hop (a local proxy/tunnel, if any)
    bool tls = false;       // this hop is TLS
    // The request path without the query string, as sent (NOT percent-decoded).
    std::string_view path = {};
    // For a prefix route ("/api/*"): the raw rest after "/api/" ("x/y" for
    // "/api/x/y", empty for "/api" and "/api/"). Empty for exact routes.
    // NOT percent-decoded and may contain ".." segments: check it before
    // using it as a file name.
    std::string_view subpath = {};
    // Parsed query parameters (see QueryParams).
    const QueryParams& query = no_query_params();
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
    std::string path;          // exact ("/", "/status") or prefix ("/api/*", "/*");
                               // "/mcp" and "/mcp/*" are reserved
    HttpRouteHandler handler;
    bool listed = true;        // false keeps the path out of the 404 answer's
                               // list of endpoints (e.g. the local-only /stats)
};

// The route serving a path, and the part of the path below its prefix.
struct HttpRouteMatch {
    const HttpRouteHandler* handler = nullptr;
    std::string_view subpath;  // empty for exact routes
};

class HttpRouteRegistry {
public:
    // Registering a path twice replaces the earlier handler. A "*" is only
    // allowed as the last segment ("/api/*").
    void register_route(HttpRouteDefinition def) {
        const auto star = def.path.find('*');
        const bool bad_star = star != std::string::npos &&
            (star + 1 != def.path.size() || def.path.size() < 2 || def.path[star - 1] != '/');
        if (def.path.empty() || def.path.front() != '/' || def.path == "/mcp" || def.path == "/mcp/*" || bad_star) {
            throw std::invalid_argument("invalid HTTP route path: " + def.path);
        }
        if (def.listed) unlisted_.erase(def.path); else unlisted_.insert(def.path);
        routes_[std::move(def.path)] = std::move(def.handler);
    }

    // The route for a request path (without query string): the exact route,
    // else the longest matching prefix route. "/mcp" never matches.
    std::optional<HttpRouteMatch> match(std::string_view path) const {
        if (path == "/mcp") return std::nullopt;
        if (auto it = routes_.find(std::string(path)); it != routes_.end()) {
            return HttpRouteMatch{&it->second, {}};
        }
        std::optional<HttpRouteMatch> best;
        std::size_t best_len = 0;
        for (const auto& [route, handler] : routes_) {
            if (!route.ends_with("/*")) continue;
            const std::string_view base = std::string_view(route).substr(0, route.size() - 1);  // "/api/"
            const std::string_view stem = base.substr(0, base.size() - 1);                       // "/api"
            std::optional<std::string_view> sub;
            if (path.starts_with(base)) sub = path.substr(base.size());
            else if (!stem.empty() && path == stem) sub = std::string_view{};
            if (sub && (!best || base.size() > best_len)) {
                best = HttpRouteMatch{&handler, *sub};
                best_len = base.size();
            }
        }
        return best;
    }

    const HttpRouteHandler* find(std::string_view path) const {
        auto m = match(path);
        return m ? m->handler : nullptr;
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

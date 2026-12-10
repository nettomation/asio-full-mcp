// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/env.hpp"
#include "asio_full_mcp/utc_time.hpp"

#include <ctime>

// ============================================================================
// /stats: usage numbers for the operator, on this machine only
//
//   /stats       a small HTML page
//   /stats.json  the same numbers as JSON (for scripts)
//
// Content: uptime, open MCP sessions (and how many were opened since start),
// tool calls per tool with error counts, plus the plugins' sections
// (ServerStats::add_section). Counts only, no personal data.
//
// Local only: answered only when the TCP peer is loopback AND the request
// carries no proxy headers. Requests through a tunnel or reverse proxy on
// this machine (Cloudflare Tunnel adds CF-Connecting-IP, others
// X-Forwarded-For / Forwarded) get the same 404 as an unknown path, and the
// paths are left out of the 404's list of endpoints. So
//   curl -sk https://127.0.0.1:<port>/stats
// on the server works, while https://<public host>/stats is "not found".
// MCP_STATS=0 turns the pages (and the hourly log line) off.
// ============================================================================

inline bool stats_enabled() {
    const char* v = std::getenv("MCP_STATS");
    if (v == nullptr || *v == '\0') return true;
    const std::string_view s(v);
    return !(s == "0" || s == "false" || s == "off" || s == "no");
}

// A request made on this machine directly, not forwarded by a local proxy.
inline bool is_local_request(const HttpRouteRequest& r) {
    if (!r.peer.is_loopback()) return false;
    for (const char* h : {"CF-Connecting-IP", "CF-Ray", "X-Forwarded-For", "X-Real-IP", "Forwarded"}) {
        if (r.req.find(h) != r.req.end()) return false;
    }
    return true;
}

// Every number shown on /stats.
inline json stats_json(McpServerState& state) {
    const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - state.start_time).count();
    json out = {
        {"uptime_seconds", uptime},
        {"sessions", {{"open", state.sessions.live_session_count()},
                      {"opened_since_start", state.sessions.sessions_created()},
                      {"limit", state.sessions.max_sessions()}}},
    };
    out.update(state.stats.snapshot());
    return out;
}

namespace stats_detail {

inline std::string html_escape(std::string_view s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

inline void render(std::ostringstream& html, const json& j) {
    html << "<ul>";
    for (const auto& [key, value] : j.items()) {
        html << "<li><b>" << html_escape(key) << "</b>";
        if (value.is_object()) {
            render(html, value);
        } else {
            html << ": " << html_escape(value.is_string() ? value.get<std::string>() : value.dump());
        }
        html << "</li>";
    }
    html << "</ul>";
}

inline std::string utc_now() {
    const std::tm tm = utc_tm(std::time(nullptr));
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S UTC", &tm);
    return buf;
}

inline std::string uptime_text(long long seconds) {
    std::ostringstream s;
    s << seconds / 86400 << " d " << seconds % 86400 / 3600 << " h " << seconds % 3600 / 60 << " min";
    return s.str();
}

} // namespace stats_detail

inline std::string render_stats_page(const json& stats) {
    std::ostringstream html;
    html << "<!doctype html><html><head><meta charset=\"utf-8\"><title>Server statistics</title>"
            "<style>body{font-family:sans-serif;max-width:40em;margin:2em auto;line-height:1.5}"
            "ul{margin:0}</style></head><body><h1>Server statistics</h1><p>"
         << stats_detail::utc_now() << " &middot; up "
         << stats_detail::uptime_text(stats.value("uptime_seconds", 0LL))
         << ". Counts since the last start; no personal data. "
            "<a href=\"/stats.json\">JSON</a></p>";
    stats_detail::render(html, stats);
    html << "</body></html>";
    return html.str();
}

inline void register_stats_routes(McpServerState& state) {
    McpServerState* s = &state;  // the routes live in the state itself
    auto route = [s](bool as_json) {
        return [s, as_json](const HttpRouteRequest& r) -> net::awaitable<HttpResponse> {
            // Same answer as for an unknown path.
            if (!is_local_request(r)) co_return endpoint_not_found(r.req.version(), s->http_routes);
            const json stats = stats_json(*s);
            auto res = text_response(r.req.version(), http::status::ok,
                                     as_json ? stats.dump(2) : render_stats_page(stats), r.req.keep_alive(),
                                     as_json ? "application/json" : "text/html; charset=utf-8");
            res.set(http::field::cache_control, "no-store");
            co_return res;
        };
    };
    state.http_routes.register_route({.path = "/stats", .handler = route(false), .listed = false});
    state.http_routes.register_route({.path = "/stats.json", .handler = route(true), .listed = false});
}

// One line for the server log: "stats {json}" (see run_server.cpp).
inline std::string stats_log_line(McpServerState& state) {
    return "stats " + stats_json(state).dump();
}

// MCP_STATS_LOG_MINUTES (default 60, 0 = off): interval of the log line.
inline std::chrono::minutes stats_log_interval() {
    if (!stats_enabled()) return std::chrono::minutes(0);
    return std::chrono::minutes(env_long("MCP_STATS_LOG_MINUTES", 60, 0));
}

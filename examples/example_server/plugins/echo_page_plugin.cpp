// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/html_page.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: "echo_page" - a plain HTTP prefix route next to /mcp
//
// "/echo/*" serves /echo and everything below it. The page shows the part of
// the path after "/echo/" (the subpath) and the "name" query parameter:
//
//   curl 'http://127.0.0.1:8080/echo/a/b?name=Jane+Doe'
//
// Both come from the client, so they are HTML-escaped before output.
// ============================================================================

namespace {

void register_echo_page(McpServerState& state) {
    state.http_routes.register_route({
        .path = "/echo/*",
        .handler = [](const HttpRouteRequest& r) -> net::awaitable<HttpResponse> {
            if (r.req.method() != http::verb::get && r.req.method() != http::verb::head) {
                co_return method_not_allowed(r.req.version(), "GET, HEAD", "");
            }
            const std::string name = r.query.get("name").value_or("stranger");
            const std::string body =
                "<!doctype html><meta charset=\"utf-8\"><title>Echo</title>"
                "<p>Hello, " + mcp_oauth::html_escape(name) + "!</p>"
                "<p>Subpath: <code>" + mcp_oauth::html_escape(r.subpath) + "</code></p>";
            co_return text_response(r.req.version(), http::status::ok, body, std::nullopt,
                                    "text/html; charset=utf-8");
        },
    });
}

}  // namespace

REGISTER_MCP_PLUGIN("echo_page", register_echo_page);

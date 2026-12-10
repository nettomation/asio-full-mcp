// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: server-introspection resources
//
// Registers "config://server/settings" and "status://system/uptime", two
// static resources that expose live information about the running server
// instance.
// ============================================================================

namespace {

void register_server_resources(McpServerState& state) {
    state.resources.register_resource({
        .uri = "config://server/settings",
        .name = "Server Configuration",
        .description = "Active MCP server runtime settings and capabilities",
        .mime_type = "application/json",
        .reader = [&state](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            json settings = {
                {"serverName", state.server_info["name"]},
                {"protocolVersion", "2025-03-26"},
                {"workerThreads", state.worker_threads},
                {"tlsEnabled", state.tls_enabled},
                {"sessionTrackingEnabled", state.session_tracking_enabled},
                {"activeHttpSessions", state.sessions.active_session_count()},
                {"chunkedSseEnabled", true},
                {"gracefulShutdownEnabled", true}
            };
            co_return ResourceContent::from_text(uri, "application/json", settings.dump(2));
        }
    });

    state.resources.register_resource({
        .uri = "status://system/uptime",
        .name = "System Uptime",
        .description = "Current server uptime in seconds",
        .mime_type = "text/plain",
        .reader = [start = state.start_time](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - start
            ).count();
            co_return ResourceContent::from_text(
                uri,
                "text/plain",
                "Server uptime: " + std::to_string(elapsed) + " seconds"
            );
        }
    });
}

} // namespace

REGISTER_MCP_PLUGIN("server_resources", register_server_resources);

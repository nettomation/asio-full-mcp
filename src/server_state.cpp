// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "stats_routes.hpp"

namespace asio_full_mcp {

namespace {
std::optional<ServerIdentity>& app_identity_slot() {
    static std::optional<ServerIdentity> identity;
    return identity;
}
} // namespace

ServerIdentity default_server_identity() {
    return ServerIdentity{.name = "asio-full-mcp", .version = std::string(library_version())};
}

json server_info_json(const ServerIdentity& identity) {
    const ServerIdentity fallback = default_server_identity();
    json info = {
        {"name", identity.name.empty() ? fallback.name : identity.name},
        {"version", identity.version.empty() ? fallback.version : identity.version},
    };
    if (!identity.title.empty()) info["title"] = identity.title;
    if (!identity.website_url.empty()) info["websiteUrl"] = identity.website_url;
    if (identity.icons.is_array() && !identity.icons.empty()) info["icons"] = identity.icons;
    return info;
}

void set_server_identity(ServerIdentity identity) { app_identity_slot() = std::move(identity); }

void clear_server_identity() { app_identity_slot().reset(); }

std::optional<ServerIdentity> app_server_identity() { return app_identity_slot(); }

} // namespace asio_full_mcp

std::shared_ptr<McpServerState> build_default_server(
    unsigned int worker_threads,
    bool tls_enabled,
    bool session_tracking_enabled
) {
    auto state = std::make_shared<McpServerState>();
    state->worker_threads = worker_threads;
    state->tls_enabled = tls_enabled;
    state->session_tracking_enabled = session_tracking_enabled;
    state->wire_list_changed_notifications();
    if (stats_enabled()) register_stats_routes(*state);

    // Tools, resources, prompts and pages come from plugins (the
    // application's own, examples/example_server/plugins/), each registered with PluginRegistry via
    // REGISTER_MCP_PLUGIN at static-init time. This
    // keeps server_state.cpp free of feature-specific code: adding,
    // removing, or disabling a plugin never requires touching this file.
    // MCP_DISABLED_PLUGINS (comma-separated plugin names, e.g. "multiply")
    // switches linked-in plugins off without rebuilding. Which plugins exist
    // at all is decided at link time (see CMakeLists.txt: the demo plugins
    // are not linked into mcp_server).
    const auto disabled = PluginRegistry::parse_list(std::getenv("MCP_DISABLED_PLUGINS"));
    for (const auto& name : PluginRegistry::instance().apply_enabled(*state, disabled)) {
        std::cerr << "Plugin disabled by MCP_DISABLED_PLUGINS: " << name << "\n";
    }
    // The application's identity beats any plugin's (server_identity.hpp).
    if (auto identity = asio_full_mcp::app_server_identity()) {
        state->server_info = asio_full_mcp::server_info_json(*identity);
    }

    return state;
}

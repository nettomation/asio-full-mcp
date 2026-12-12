// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "shutdown_coordinator.hpp"
#include "session_manager.hpp"
#include "tool_registry.hpp"
#include "resource_registry.hpp"
#include "prompt_registry.hpp"
#include "notification_hub.hpp"
#include "http_routes.hpp"
#include "websocket_routes.hpp"
#include "client_requests.hpp"
#include "mcp_auth.hpp"
#include "host_validation.hpp"
#include "server_stats.hpp"
#include "server_identity.hpp"

// ============================================================================
// McpServerState: everything a server instance has
//
// The registries plugins fill (tools, resources, prompts, HTTP pages), the
// session and shutdown managers, the notification hub, and runtime flags.
// Transports and the dispatcher get a reference to it.
// ============================================================================

struct McpServerState {
    ToolRegistry tools;
    ResourceRegistry resources;
    PromptRegistry prompts;
    ShutdownCoordinator shutdown;
    SessionManager sessions;
    NotificationHub notifications;
    PendingClientRequests client_requests;  // our elicitation/create requests awaiting the client's answer
    HttpRouteRegistry http_routes;  // plugin pages besides /mcp (e.g. the OAuth sign-in page)
    WebSocketRouteRegistry websocket_routes;  // plugin WebSocket endpoints besides /mcp
    ServerStats stats;  // usage counts for the local /stats page (stats_routes.hpp)
    std::optional<McpAuthConfig> mcp_auth;  // bearer-token protection of /mcp; see enable_mcp_auth()
    HostValidation host_validation;  // DNS-rebinding protection (Host/Origin), see host_validation.hpp
    std::chrono::steady_clock::time_point start_time = std::chrono::steady_clock::now();
    unsigned int worker_threads = 1;
    bool tls_enabled = false;
    bool session_tracking_enabled = true;
    // "serverInfo" (initialize, server/discover, 2026-07-28 result _meta).
    // Read-only for plugins: set it with set_server_identity(), see
    // server_identity.hpp for who wins.
    json server_info = asio_full_mcp::server_info_json(asio_full_mcp::default_server_identity());

    // A plugin's identity for this server. The first call wins; later ones
    // are ignored and return false. The application's
    // asio_full_mcp::set_server_identity() overrides it.
    bool set_server_identity(const ServerIdentity& identity) {
        if (server_identity_from_plugin_) return false;
        server_identity_from_plugin_ = true;
        server_info = asio_full_mcp::server_info_json(identity);
        return true;
    }

    // Wires up the registries' change callbacks to publish the
    // corresponding notifications/*/list_changed message on the
    // NotificationHub. Must be called once after construction.
    void wire_list_changed_notifications() {
        tools.set_change_callback([this]() { notify_tools_list_changed(); });
        resources.set_change_callback([this]() { notify_resources_list_changed(); });
        prompts.set_change_callback([this]() { notify_prompts_list_changed(); });
    }

    // For plugins: the content of resource `uri` has changed (e.g. a device
    // reading). Sends notifications/resources/updated to every client that
    // subscribed to exactly this URI (2026-07-28: subscriptions/listen with
    // resourceSubscriptions); nobody else gets it. Non-blocking, callable
    // from any thread, also through a const reference (tool handlers).
    void notify_resource_updated(const std::string& uri) const {
        notifications.publish_notification(json{
            {"jsonrpc", "2.0"},
            {"method", "notifications/resources/updated"},
            {"params", {{"uri", uri}}}
        });
    }

    // For plugins whose tool/prompt/resource list changes without a registry
    // call (e.g. tools enabled per user): tells subscribed clients to fetch
    // the list again. Registry changes already do this by themselves
    // (wire_list_changed_notifications()).
    void notify_tools_list_changed() const { notifications.publish("notifications/tools/list_changed"); }
    void notify_prompts_list_changed() const { notifications.publish("notifications/prompts/list_changed"); }
    void notify_resources_list_changed() const { notifications.publish("notifications/resources/list_changed"); }

private:
    bool server_identity_from_plugin_ = false;
};


// Creates the server state and applies every plugin linked into this binary
// (except those named in MCP_DISABLED_PLUGINS), then the application's
// server identity if it set one (asio_full_mcp::set_server_identity()).
std::shared_ptr<McpServerState> build_default_server(
    unsigned int worker_threads,
    bool tls_enabled,
    bool session_tracking_enabled
);

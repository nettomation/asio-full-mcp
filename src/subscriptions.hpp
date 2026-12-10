// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/notification_hub.hpp"

#include <variant>

// ============================================================================
// subscriptions/listen (MCP 2026-07-28, spec basic/patterns/subscriptions)
//
// One long-lived request whose response is a stream of the notifications the
// client opted in to (tools/prompts/resources list changes, updates of given
// resource URIs). It replaces the HTTP GET stream and resources/subscribe of
// the session-based revisions, which keep theirs unchanged. The messages:
//   1. notifications/subscriptions/acknowledged (first, with the filter the
//      server agreed to honor),
//   2. the wanted notifications, each tagged with
//      _meta["io.modelcontextprotocol/subscriptionId"] = the request's id,
//   3. only when the SERVER ends it (shutdown): the JSON-RPC result
//      {resultType: "complete"} with the same tag. A client cancel (closing
//      the HTTP stream, notifications/cancelled on stdio/WebSocket) or a
//      transport drop gets no response.
// The protocol pieces live here; the transports serve them from the same
// NotificationHub subscription (SessionScope::open_listen()): HTTP as an SSE
// response to the POST (http_mcp_endpoint.cpp), stdio and WebSocket on the
// connection's message stream (rpc_session.cpp, several per connection).
// ============================================================================

namespace mcp_subscriptions {

inline constexpr const char* kMethod = "subscriptions/listen";
inline constexpr const char* kSubscriptionIdKey = "io.modelcontextprotocol/subscriptionId";

// Sanity caps on one request's resourceSubscriptions (-32602 beyond).
inline constexpr std::size_t kMaxResourceSubscriptions = 256;
inline constexpr std::size_t kMaxUriLength = 2048;
// Open listen subscriptions per stdio/WebSocket connection (each HTTP POST
// is its own connection). Server-wide: NotificationHub::max_listen_subscriptions().
inline constexpr std::size_t kMaxListensPerConnection = 16;

// params.notifications of a subscriptions/listen request as a filter, or the
// reason it is invalid (answered with -32602). "notifications" is required
// (schema SubscriptionsListenRequestParams); each field in it is optional,
// booleans must be booleans, resourceSubscriptions an array of non-empty
// strings (duplicates collapse).
inline std::variant<NotificationFilter, std::string> parse_filter(const json& rpc_req) {
    const auto params = rpc_req.find("params");
    if (params == rpc_req.end() || !params->is_object()) return std::string("params must be an object");
    const auto notes = params->find("notifications");
    if (notes == params->end() || !notes->is_object()) return std::string("notifications must be an object");
    NotificationFilter filter;
    const std::pair<const char*, bool NotificationFilter::*> flags[] = {
        {"toolsListChanged", &NotificationFilter::tools_list_changed},
        {"promptsListChanged", &NotificationFilter::prompts_list_changed},
        {"resourcesListChanged", &NotificationFilter::resources_list_changed},
    };
    for (const auto& [name, member] : flags) {
        const auto it = notes->find(name);
        if (it == notes->end()) continue;
        if (!it->is_boolean()) return std::string("notifications.") + name + " must be a boolean";
        filter.*member = it->get<bool>();
    }
    if (const auto uris = notes->find("resourceSubscriptions"); uris != notes->end()) {
        if (!uris->is_array()) return std::string("notifications.resourceSubscriptions must be an array");
        if (uris->size() > kMaxResourceSubscriptions) {
            return "notifications.resourceSubscriptions: at most " + std::to_string(kMaxResourceSubscriptions) +
                   " URIs per subscription";
        }
        for (const auto& uri : *uris) {
            if (!uri.is_string() || uri.get_ref<const std::string&>().empty() ||
                uri.get_ref<const std::string&>().size() > kMaxUriLength) {
                return std::string("notifications.resourceSubscriptions must hold non-empty URI strings");
            }
            filter.resource_uris.insert(uri.get<std::string>());
        }
    }
    return filter;
}

// The SubscriptionFilter the server honors, as sent in the acknowledgment:
// only the types that are on (every type of the filter is supported).
inline json filter_to_json(const NotificationFilter& filter) {
    json out = json::object();
    if (filter.tools_list_changed) out["toolsListChanged"] = true;
    if (filter.prompts_list_changed) out["promptsListChanged"] = true;
    if (filter.resources_list_changed) out["resourcesListChanged"] = true;
    if (!filter.resource_uris.empty()) {
        out["resourceSubscriptions"] = json::array();
        for (const auto& uri : filter.resource_uris) out["resourceSubscriptions"].push_back(uri);
    }
    return out;
}

// `note` as delivered on subscription `id`: _meta.subscriptionId added.
inline json tag_notification(json note, const json& id) {
    json& params = note["params"];
    if (!params.is_object()) params = json::object();
    json& meta = params["_meta"];
    if (!meta.is_object()) meta = json::object();
    meta[kSubscriptionIdKey] = id;
    return note;
}

// The first message of subscription `id`.
inline json acknowledgment(const json& id, const NotificationFilter& filter) {
    return tag_notification(json{{"jsonrpc", "2.0"},
                                 {"method", "notifications/subscriptions/acknowledged"},
                                 {"params", {{"notifications", filter_to_json(filter)}}}},
                            id);
}

// The response that ends subscription `id` gracefully (server side only),
// a SubscriptionsListenResult.
inline json graceful_end(const json& id, const json& server_info) {
    return json{{"jsonrpc", "2.0"},
                {"id", id},
                {"result", {{"resultType", "complete"},
                            {"_meta", {{kSubscriptionIdKey, id},
                                       {"io.modelcontextprotocol/serverInfo", server_info}}}}}};
}

} // namespace mcp_subscriptions

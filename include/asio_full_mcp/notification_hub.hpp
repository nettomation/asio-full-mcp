// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "env.hpp"
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <set>

// ============================================================================
// Notification Hub
//
// Lightweight pub/sub mechanism used to deliver server-initiated MCP
// notifications (notifications/*/list_changed, notifications/resources/updated)
// to every transport connection that has subscribed to receive them. Each
// subscriber gets its own bounded async channel and a NotificationFilter;
// publish() enqueues a message onto every active channel whose filter wants
// it, without blocking the caller (registry mutations happen on arbitrary
// threads/coroutines and must not await transport I/O directly).
//
// Subscribers: the session streams of 2025-11-25 and earlier (HTTP GET
// stream, stdio/WebSocket connections after `initialize`) take every list
// change (NotificationFilter::list_changes()) plus updates of the URIs their
// session subscribed to with resources/subscribe (resource_subscribed);
// 2026-07-28 subscriptions/listen streams take exactly what the client asked
// for (src/subscriptions.hpp).
// Plugins publish through McpServerState (notify_resource_updated()).
// ============================================================================

// Which notifications one subscriber wants. The four kinds of the 2026-07-28
// SubscriptionFilter (spec basic/patterns/subscriptions): the three list
// changes and resource updates for given URIs (exact match).
struct NotificationFilter {
    bool tools_list_changed = false;
    bool prompts_list_changed = false;
    bool resources_list_changed = false;
    std::set<std::string> resource_uris;  // notifications/resources/updated for these
    // Also notifications/resources/updated for each URI this returns true
    // for: a 2025-11-25 session stream asks its session (resources/subscribe,
    // SessionManager::resource_subscribed()). Called while the hub publishes,
    // under the hub's lock: must not call back into the hub.
    std::function<bool(const std::string& uri)> resource_subscribed = nullptr;

    // Every list change, no resource updates: what the session-based
    // revisions have always received on their stream.
    static NotificationFilter list_changes() {
        NotificationFilter f;
        f.tools_list_changed = f.prompts_list_changed = f.resources_list_changed = true;
        return f;
    }

    bool wants(const json& note) const {
        const auto method = note.find("method");
        if (method == note.end() || !method->is_string()) return false;
        const std::string& m = method->get_ref<const std::string&>();
        if (m == "notifications/tools/list_changed") return tools_list_changed;
        if (m == "notifications/prompts/list_changed") return prompts_list_changed;
        if (m == "notifications/resources/list_changed") return resources_list_changed;
        if (m == "notifications/resources/updated") {
            const auto params = note.find("params");
            if (params == note.end() || !params->is_object()) return false;
            const auto uri = params->find("uri");
            if (uri == params->end() || !uri->is_string()) return false;
            const std::string& u = uri->get_ref<const std::string&>();
            return resource_uris.count(u) > 0 || (resource_subscribed && resource_subscribed(u));
        }
        return false;
    }
};

class NotificationHub {
public:
    // Thread-safe: publish() runs on whichever thread changed a registry or
    // called notify_*() (e.g. a tool call on another connection's strand),
    // while the subscriber receives on its own.
    using Channel = net::experimental::concurrent_channel<void(boost::system::error_code, json)>;

    // Registers a new subscriber bound to the given executor. The returned
    // channel yields one JSON notification per async_receive() call: those
    // `filter` wants. After close_all() (shutdown) the channel comes back
    // already closed, so a stream opened during shutdown ends at once.
    std::pair<std::size_t, std::shared_ptr<Channel>> subscribe(
        net::any_io_executor exec, NotificationFilter filter = NotificationFilter::list_changes()) const {
        auto channel = std::make_shared<Channel>(exec, 64);
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t id = next_id_++;
        if (closed_) {
            channel->close();
            return {id, channel};
        }
        subscribers_.emplace(id, Subscriber{channel, std::move(filter), false});
        return {id, channel};
    }

    // Like subscribe(), for a subscriptions/listen stream: counted against
    // max_listen_subscriptions() (all transports together). Returns a null
    // channel when that many are open already.
    std::pair<std::size_t, std::shared_ptr<Channel>> subscribe_listen(net::any_io_executor exec,
                                                                      NotificationFilter filter) const {
        auto channel = std::make_shared<Channel>(exec, 64);
        std::lock_guard<std::mutex> lock(mutex_);
        if (!closed_ && listen_count_ >= max_listen_) return {0, nullptr};
        std::size_t id = next_id_++;
        if (closed_) {
            channel->close();
            return {id, channel};
        }
        subscribers_.emplace(id, Subscriber{channel, std::move(filter), true});
        ++listen_count_;
        return {id, channel};
    }

    // Removes and closes a subscriber's channel, waking up any pending
    // async_receive() with an operation_aborted-style error.
    void unsubscribe(std::size_t id) const {

        std::shared_ptr<Channel> channel;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = subscribers_.find(id);
            if (it != subscribers_.end()) {
                channel = it->second.channel;
                if (it->second.listen) --listen_count_;
                subscribers_.erase(it);
            }
        }
        if (channel) {
            channel->close();
        }
    }

    // Closes every subscriber channel (used on shutdown); later subscribe()
    // calls get a closed channel. A long-lived SSE notification stream parks
    // in async_receive() with no socket operation pending, so closing its
    // socket does not wake it; closing the channel does. close() is posted
    // to each channel's executor so it never races a receive running on
    // another worker thread.
    void close_all() const {
        std::unordered_map<std::size_t, Subscriber> copy;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
            copy.swap(subscribers_);
            listen_count_ = 0;
        }
        for (auto& [id, sub] : copy) {
            net::post(sub.channel->get_executor(), [channel = sub.channel]() { channel->close(); });
        }
    }

    // Publishes a parameterless list-changed style notification. Non-blocking;
    // see publish_notification().
    void publish(std::string method) const {
        publish_notification(json{{"jsonrpc", "2.0"}, {"method", std::move(method)}});
    }

    // Publishes a complete notification message to every subscriber whose
    // filter wants it. Non-blocking; drops the message for any subscriber
    // whose channel is currently full rather than stalling the publisher.
    void publish_notification(const json& note) const {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& [id, sub] : subscribers_) {
            if (sub.filter.wants(note)) sub.channel->try_send(boost::system::error_code{}, note);
        }
    }

    std::size_t subscriber_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return subscribers_.size();
    }

    // Open subscriptions/listen streams of all transports.
    std::size_t listen_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return listen_count_;
    }

    // Upper bound on open subscriptions/listen streams. Defaults to
    // MCP_MAX_SESSIONS (default 1000): a listen stream is the 2026-07-28
    // counterpart of a session's notification stream.
    std::size_t max_listen_subscriptions() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return max_listen_;
    }
    void set_max_listen_subscriptions(std::size_t n) const {
        std::lock_guard<std::mutex> lock(mutex_);
        max_listen_ = n;
    }

private:
    struct Subscriber {
        std::shared_ptr<Channel> channel;
        NotificationFilter filter;
        bool listen = false;  // counted in listen_count_
    };

    mutable std::mutex mutex_;
    mutable std::size_t next_id_ = 1;
    mutable bool closed_ = false;
    mutable std::size_t listen_count_ = 0;
    mutable std::size_t max_listen_ = static_cast<std::size_t>(env_long("MCP_MAX_SESSIONS", 1000, 1));
    mutable std::unordered_map<std::size_t, Subscriber> subscribers_;
};

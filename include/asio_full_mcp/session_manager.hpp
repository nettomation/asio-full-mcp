// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "env.hpp"
#include "logging.hpp"
#include <openssl/rand.h>
#include <set>

// ============================================================================
// MCP sessions
//
// One session per client connection on every transport: an HTTP client
// (identified by the Mcp-Session-Id header), a WebSocket connection, or the
// stdio process. Sessions expire after an inactivity TTL (30 min), can be
// terminated explicitly, and are capped by MCP_MAX_SESSIONS. Thread-safe.
// ============================================================================

struct McpClientSession {
    std::string id;
    std::string protocol_version;
    json client_info;
    bool initialized_notification_received = false;
    json client_capabilities = json::object();  // "capabilities" from initialize
    std::chrono::steady_clock::time_point created_at;
    std::chrono::steady_clock::time_point last_activity;
    // Minimum level of notifications/message, from logging/setLevel; none
    // until the client sends it (no log messages).
    std::optional<LogLevel> log_level;
    // The client sent `initialize` (record_initialize()): a session-based
    // client, which gets the list_changed notifications on its stream.
    bool initialize_received = false;
    // URIs from resources/subscribe: the session's stream gets
    // notifications/resources/updated for these (exact match).
    std::set<std::string> resource_subscriptions{};
};

// The outcome of SessionManager::subscribe_resource().
enum class ResourceSubscribeResult { subscribed, too_many, no_session };

class SessionManager {
public:
    explicit SessionManager(std::chrono::seconds ttl = std::chrono::minutes(30),
                            std::size_t max_sessions = default_max_sessions())
        : session_ttl_(ttl), max_sessions_(max_sessions) {}

    // MCP_MAX_SESSIONS (default 1000): upper bound on live sessions, so a
    // client looping on `initialize` cannot grow memory without limit.
    static std::size_t default_max_sessions() {
        return static_cast<std::size_t>(env_long("MCP_MAX_SESSIONS", 1000, 1));
    }

    // Generates a cryptographically random 128-bit hex session ID
    static std::string generate_session_id() {
        unsigned char buf[16]{};
        if (RAND_bytes(buf, sizeof(buf)) != 1) {
            throw std::runtime_error("OpenSSL RAND_bytes failed");
        }
        std::ostringstream oss;
        oss << std::hex << std::setfill('0');
        for (unsigned char byte : buf) {
            oss << std::setw(2) << static_cast<unsigned int>(byte);
        }
        return oss.str();
    }

    // Returns an empty string when the session table is full (after pruning
    // expired sessions); callers must answer 503 instead of a session id.
    std::string create_session(std::string protocol_version, json client_info) {
        std::string id = generate_session_id();
        auto now = std::chrono::steady_clock::now();

        std::lock_guard<std::mutex> lock(mutex_);
        prune_expired_locked(now);
        if (sessions_.size() >= max_sessions_) return "";
        ++created_;
        sessions_.emplace(id, McpClientSession{
            id,
            std::move(protocol_version),
            std::move(client_info),
            false,
            json::object(),
            now,
            now,
            std::nullopt,
            false,
            {}
        });
        return id;
    }

    // Called by the dispatcher on `initialize` (every transport): keeps the
    // negotiated revision, the client's info and its declared capabilities
    // for the session (read back per request, see request_context.hpp).
    // const like the rest of the dispatcher's view of the server state; no-op
    // for unknown ids.
    void record_initialize(const std::string& id, std::string protocol_version, json client_info,
                           json capabilities) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        if (it == sessions_.end()) return;
        it->second.protocol_version = std::move(protocol_version);
        it->second.client_info = std::move(client_info);
        it->second.client_capabilities = std::move(capabilities);
        it->second.initialize_received = true;
    }

    // Whether the session's client has sent `initialize` (false for unknown
    // ids).
    bool initialize_received(const std::string& id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        return it != sessions_.end() && it->second.initialize_received;
    }

    // logging/setLevel (2025-11-25 and earlier): later tool calls of this
    // session send notifications/message at `level` and above. Returns false
    // for unknown ids. const like record_initialize().
    bool set_log_level(const std::string& id, LogLevel level) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        if (it == sessions_.end()) return false;
        it->second.log_level = level;
        return true;
    }

    // resources/subscribe (2025-11-25 and earlier): the session's stream gets
    // notifications/resources/updated for `uri` from now on. At most `max`
    // URIs per session (subscribing one again counts once). const like
    // set_log_level().
    ResourceSubscribeResult subscribe_resource(const std::string& id, const std::string& uri,
                                               std::size_t max) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        if (id.empty() || it == sessions_.end()) return ResourceSubscribeResult::no_session;
        auto& uris = it->second.resource_subscriptions;
        if (!uris.count(uri) && uris.size() >= max) return ResourceSubscribeResult::too_many;
        uris.insert(uri);
        return ResourceSubscribeResult::subscribed;
    }

    // resources/unsubscribe: no more updates for `uri`. False if the session
    // had not subscribed to it (or is unknown).
    bool unsubscribe_resource(const std::string& id, const std::string& uri) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        return it != sessions_.end() && it->second.resource_subscriptions.erase(uri) > 0;
    }

    // Whether the session subscribed to `uri` (false for unknown ids). Called
    // by the NotificationHub while it publishes.
    bool resource_subscribed(const std::string& id, const std::string& uri) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        return it != sessions_.end() && it->second.resource_subscriptions.count(uri) > 0;
    }

    // The session's level from logging/setLevel (nullopt: never set, or
    // unknown id).
    std::optional<LogLevel> log_level(const std::string& id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        return it == sessions_.end() ? std::nullopt : it->second.log_level;
    }

    // A copy of the session's record, or nullopt for unknown ids.
    std::optional<McpClientSession> snapshot(const std::string& id) const {
        if (id.empty()) return std::nullopt;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        if (it == sessions_.end()) return std::nullopt;
        return it->second;
    }

    // The capabilities the client declared in initialize ({} if unknown).
    json client_capabilities(const std::string& id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        return it == sessions_.end() ? json::object() : it->second.client_capabilities;
    }

    // Validates that a session exists and is not expired, updating last_activity
    bool validate_and_touch(const std::string& id) {
        if (id.empty() || !is_visible_ascii(id)) return false;

        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(mutex_);
        prune_expired_locked(now);

        auto it = sessions_.find(id);
        if (it == sessions_.end()) {
            return false;
        }
        it->second.last_activity = now;
        return true;
    }

    void mark_initialized(const std::string& id) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(id);
        if (it != sessions_.end()) {
            it->second.initialized_notification_received = true;
            it->second.last_activity = std::chrono::steady_clock::now();
        }
    }

    // Explicit termination via HTTP DELETE /mcp
    bool terminate_session(const std::string& id) {
        std::lock_guard<std::mutex> lock(mutex_);
        return sessions_.erase(id) > 0;
    }

    std::size_t active_session_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return sessions_.size();
    }

    // Like active_session_count(), but drops expired sessions first (they
    // are otherwise only pruned when a new session is created).
    std::size_t live_session_count() {
        std::lock_guard<std::mutex> lock(mutex_);
        prune_expired_locked(std::chrono::steady_clock::now());
        return sessions_.size();
    }

    // Sessions created since start (for /stats).
    std::uint64_t sessions_created() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return created_;
    }

    std::size_t max_sessions() const noexcept { return max_sessions_; }

private:
    // Per MCP spec, Mcp-Session-Id MUST only contain visible ASCII (0x21..0x7E)
    static bool is_visible_ascii(const std::string& s) {
        return std::all_of(s.begin(), s.end(), [](unsigned char c) {
            return c >= 0x21 && c <= 0x7E;
        });
    }

    void prune_expired_locked(std::chrono::steady_clock::time_point now) {
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            if (now - it->second.last_activity > session_ttl_) {
                it = sessions_.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::chrono::seconds session_ttl_;
    std::size_t max_sessions_;
    std::uint64_t created_ = 0;
    mutable std::mutex mutex_;
    mutable std::unordered_map<std::string, McpClientSession> sessions_;  // mutable: record_initialize(), set_log_level(), subscribe_resource()
};

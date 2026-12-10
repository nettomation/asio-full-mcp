// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"

#include <deque>

// ============================================================================
// Sliding-window rate limiter
//
// Limits how often each client (any string key, usually an IP address, see
// trusted_proxy.hpp) may do something within a time window, plus a global
// cap across all clients so many IPs together can't exceed it either.
// Memory is bounded: idle clients are pruned and the table is capped; when
// it is full of active clients, new ones are refused (fail closed).
//
// Used by the HTTP transport for new MCP sessions (MCP_INIT_* settings) and
// by the core OAuth sign-in page (oauth/pages.hpp) for login attempts. Thread-safe.
// ============================================================================

class RateLimiter {
public:
    using Clock = std::chrono::steady_clock;

    struct Decision {
        bool allowed = true;
        std::chrono::seconds retry_after{0};
    };

    RateLimiter(std::size_t per_client_max, std::chrono::seconds window,
                std::size_t global_max, std::size_t max_tracked_clients = 10000)
        : per_client_max_(per_client_max), window_(window),
          global_max_(global_max), max_tracked_(max_tracked_clients) {}

    // Records an attempt from `client` at `now` if allowed. Rejected attempts
    // are not recorded, so a blocked client is not locked out forever.
    Decision check_and_record(const std::string& client, Clock::time_point now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto cutoff = now - window_;
        drop_older_than(global_, cutoff);

        auto it = clients_.find(client);
        if (it != clients_.end()) {
            drop_older_than(it->second, cutoff);
            if (it->second.size() >= per_client_max_) {
                return {false, retry_after(it->second.front(), now)};
            }
        }
        if (global_.size() >= global_max_) {
            return {false, retry_after(global_.front(), now)};
        }

        if (it == clients_.end()) {
            if (clients_.size() >= max_tracked_) prune(cutoff);
            if (clients_.size() >= max_tracked_) {
                // Table full of active clients: fail closed rather than grow.
                return {false, std::chrono::seconds(60)};
            }
            it = clients_.emplace(client, std::deque<Clock::time_point>{}).first;
        }
        it->second.push_back(now);
        global_.push_back(now);
        return {};
    }

    std::size_t tracked_clients() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return clients_.size();
    }

private:
    static void drop_older_than(std::deque<Clock::time_point>& q, Clock::time_point cutoff) {
        while (!q.empty() && q.front() <= cutoff) q.pop_front();
    }

    std::chrono::seconds retry_after(Clock::time_point oldest, Clock::time_point now) const {
        auto wait = std::chrono::ceil<std::chrono::seconds>(oldest + window_ - now);
        return std::max(wait, std::chrono::seconds(1));
    }

    void prune(Clock::time_point cutoff) {
        for (auto it = clients_.begin(); it != clients_.end();) {
            drop_older_than(it->second, cutoff);
            it = it->second.empty() ? clients_.erase(it) : std::next(it);
        }
    }

    const std::size_t per_client_max_;
    const std::chrono::seconds window_;
    const std::size_t global_max_;
    const std::size_t max_tracked_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::deque<Clock::time_point>> clients_;
    std::deque<Clock::time_point> global_;
};

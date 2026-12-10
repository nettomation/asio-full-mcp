// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

// ============================================================================
// Graceful Shutdown Coordinator
// ============================================================================

class ShutdownCoordinator {
public:
    using CancelCallback = std::function<void()>;

    bool is_shutting_down() const noexcept {
        return shutting_down_.load(std::memory_order_acquire);
    }

    std::size_t register_session(CancelCallback cb) {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (shutting_down_.load(std::memory_order_relaxed)) {
            if (cb) cb();
            return 0;
        }
        std::size_t id = next_id_++;
        active_sessions_.emplace(id, std::move(cb));
        return id;
    }

    void unregister_session(std::size_t id) {
        if (id == 0) return;
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        active_sessions_.erase(id);
    }

    std::size_t active_count() const {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        return active_sessions_.size();
    }

    void initiate_shutdown() {
        shutting_down_.store(true, std::memory_order_release);
    }

    // Callbacks run with the lock held, so unregister_session() (called by
    // the session before its frame and socket are destroyed) waits until a
    // running callback has finished. Calling them after releasing the lock
    // let a session on another thread unregister and free its stream while
    // its callback was about to touch it (use-after-free at teardown).
    // The mutex is recursive so a callback may itself unregister.
    void force_close_remaining() {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        std::unordered_map<std::size_t, CancelCallback> copy;
        copy.swap(active_sessions_);
        for (auto& [id, cb] : copy) {
            if (cb) cb();
        }
    }

private:
    std::atomic<bool> shutting_down_{false};
    mutable std::recursive_mutex mutex_;
    std::size_t next_id_ = 1;
    std::unordered_map<std::size_t, CancelCallback> active_sessions_;
};

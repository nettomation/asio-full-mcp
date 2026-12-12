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

    // `executor` is the one the connection's coroutine runs on (its strand).
    // force_close_remaining() runs the callback there, never on the calling
    // thread: Asio sockets are not thread-safe, and closing one from another
    // thread while its coroutine starts or cancels an operation on it
    // corrupts the reactor's state (SIGSEGV in epoll_reactor::cancel_ops).
    // Without an executor the callback runs on the calling thread.
    //
    // `on_shutdown_start` (optional, needs `executor`) runs on the executor
    // as soon as initiate_shutdown() is called, for connections that can end
    // politely right away (an application WebSocket sends close 1001) instead
    // of holding the drain until the grace period force-closes them.
    std::size_t register_session(CancelCallback cb, net::any_io_executor executor = {},
                                 CancelCallback on_shutdown_start = {}) {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (shutting_down_.load(std::memory_order_relaxed)) {
            if (cb) cb();  // called by the connection itself, on its executor
            return 0;
        }
        std::size_t id = next_id_++;
        active_sessions_.emplace(id, Entry{std::move(cb), std::move(executor), std::make_shared<std::atomic<bool>>(true),
                                           std::move(on_shutdown_start)});
        return id;
    }

    // Call it from the connection's executor, before the objects its
    // callback touches are destroyed: a close already queued on that
    // executor then sees the connection gone and does nothing.
    void unregister_session(std::size_t id) {
        if (id == 0) return;
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (auto it = active_sessions_.find(id); it != active_sessions_.end()) {
            it->second.live->store(false, std::memory_order_release);
            active_sessions_.erase(it);
        }
        if (auto it = closing_.find(id); it != closing_.end()) {
            it->second->store(false, std::memory_order_release);
            closing_.erase(it);
        }
    }

    std::size_t active_count() const {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        return active_sessions_.size();
    }

    // Sets the flag, then dispatches every on_shutdown_start callback to its
    // connection's executor (it runs only while the connection is still
    // registered). Only the first call does that.
    void initiate_shutdown() {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (shutting_down_.exchange(true, std::memory_order_acq_rel)) return;
        for (auto& [id, entry] : active_sessions_) {
            if (!entry.on_shutdown_start || !entry.executor) continue;
            net::dispatch(entry.executor, [cb = std::move(entry.on_shutdown_start), live = entry.live]() {
                if (live->load(std::memory_order_acquire)) cb();
            });
        }
    }

    // Callbacks without an executor run here, with the lock held, so
    // unregister_session() (called by the session before its frame and
    // socket are destroyed) waits until a running callback has finished.
    // The mutex is recursive so a callback may itself unregister.
    // Callbacks with an executor are dispatched to it and run only if the
    // session has not unregistered by then; both happen on that executor,
    // so the check and the session's teardown cannot interleave.
    void force_close_remaining() {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        std::unordered_map<std::size_t, Entry> copy;
        copy.swap(active_sessions_);
        for (auto& [id, entry] : copy) {
            if (!entry.cb) continue;
            if (!entry.executor) {
                entry.cb();
                continue;
            }
            closing_.emplace(id, entry.live);
            net::dispatch(entry.executor, [cb = std::move(entry.cb), live = entry.live]() {
                if (live->load(std::memory_order_acquire)) cb();
            });
        }
    }

private:
    std::atomic<bool> shutting_down_{false};
    mutable std::recursive_mutex mutex_;
    std::size_t next_id_ = 1;
    struct Entry {
        CancelCallback cb;
        net::any_io_executor executor;
        std::shared_ptr<std::atomic<bool>> live;  // false once unregistered
        CancelCallback on_shutdown_start = {};
    };
    std::unordered_map<std::size_t, Entry> active_sessions_;
    // Dispatched closes whose session has not unregistered yet.
    std::unordered_map<std::size_t, std::shared_ptr<std::atomic<bool>>> closing_;
};

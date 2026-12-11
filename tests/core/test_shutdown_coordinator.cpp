// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/shutdown_coordinator.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>

#include <atomic>
#include <chrono>
#include <thread>

TEST_CASE("ShutdownCoordinator starts not shutting down") {
    ShutdownCoordinator sc;
    REQUIRE_FALSE(sc.is_shutting_down());
    REQUIRE_EQ(sc.active_count(), 0u);
}

TEST_CASE("ShutdownCoordinator register/unregister tracks active count") {
    ShutdownCoordinator sc;
    std::size_t id1 = sc.register_session([]() {});
    REQUIRE_EQ(sc.active_count(), 1u);

    std::size_t id2 = sc.register_session([]() {});
    REQUIRE_EQ(sc.active_count(), 2u);
    REQUIRE(id1 != id2);

    sc.unregister_session(id1);
    REQUIRE_EQ(sc.active_count(), 1u);

    sc.unregister_session(id2);
    REQUIRE_EQ(sc.active_count(), 0u);
}

TEST_CASE("ShutdownCoordinator unregister with id 0 is a no-op") {
    ShutdownCoordinator sc;
    sc.register_session([]() {});
    sc.unregister_session(0);
    REQUIRE_EQ(sc.active_count(), 1u);
}

TEST_CASE("ShutdownCoordinator initiate_shutdown sets flag") {
    ShutdownCoordinator sc;
    REQUIRE_FALSE(sc.is_shutting_down());
    sc.initiate_shutdown();
    REQUIRE(sc.is_shutting_down());
}

TEST_CASE("ShutdownCoordinator rejects new sessions once shutting down") {
    ShutdownCoordinator sc;
    sc.initiate_shutdown();

    bool cancel_called = false;
    std::size_t id = sc.register_session([&]() { cancel_called = true; });

    // Per implementation: registering after shutdown invokes the cancel
    // callback immediately and returns id 0 (not tracked).
    REQUIRE(cancel_called);
    REQUIRE_EQ(id, 0u);
    REQUIRE_EQ(sc.active_count(), 0u);
}

TEST_CASE("ShutdownCoordinator force_close_remaining invokes all callbacks") {
    ShutdownCoordinator sc;
    int close_count = 0;

    sc.register_session([&]() { ++close_count; });
    sc.register_session([&]() { ++close_count; });
    sc.register_session([&]() { ++close_count; });

    REQUIRE_EQ(sc.active_count(), 3u);
    sc.force_close_remaining();

    REQUIRE_EQ(close_count, 3);
    REQUIRE_EQ(sc.active_count(), 0u);
}

// Regression: a session unregisters right before its frame (and the socket
// its callback references) is destroyed. force_close_remaining() used to run
// the callbacks after dropping the lock, so on another thread the session
// could unregister, return and free its stream while the callback was still
// running -> SIGSEGV in the test servers' teardown. unregister_session() must
// not return while that session's callback runs.
TEST_CASE("ShutdownCoordinator unregister waits for a running close callback") {
    ShutdownCoordinator sc;
    std::atomic<bool> in_callback{false};
    std::atomic<bool> unregistered{false};
    bool unregistered_during_callback = true;

    const std::size_t id = sc.register_session([&]() {
        in_callback = true;
        // Give the unregistering thread ample time to (wrongly) get through.
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
        while (!unregistered && std::chrono::steady_clock::now() < until) std::this_thread::yield();
        unregistered_during_callback = unregistered.load();
    });

    std::thread closer([&] { sc.force_close_remaining(); });
    while (!in_callback) std::this_thread::yield();
    std::thread owner([&] { sc.unregister_session(id); unregistered = true; });
    closer.join();
    owner.join();

    REQUIRE_FALSE(unregistered_during_callback);
    REQUIRE_EQ(sc.active_count(), 0u);
}

TEST_CASE("ShutdownCoordinator close callback may unregister its own session") {
    ShutdownCoordinator sc;
    std::size_t id = 0;
    int calls = 0;
    id = sc.register_session([&]() { ++calls; sc.unregister_session(id); });
    sc.force_close_remaining();  // must not deadlock
    REQUIRE_EQ(calls, 1);
    REQUIRE_EQ(sc.active_count(), 0u);
}

// Regression: the test servers call force_close_remaining() from the main
// thread, and run_server() from a timer handler outside the connection's
// strand. The callbacks closed the connection's socket right there, while
// its coroutine used the same socket on the io thread (Asio sockets are not
// thread-safe): SIGSEGV in epoll_reactor::cancel_ops at teardown. A
// callback registered with an executor must run on that executor.
TEST_CASE("ShutdownCoordinator runs a close callback on the connection's executor") {
    ShutdownCoordinator sc;
    net::io_context ioc;
    auto strand = net::make_strand(ioc);
    auto work = net::make_work_guard(ioc);
    std::thread io([&] { ioc.run(); });
    std::atomic<bool> ran{false};
    std::atomic<bool> on_strand{false};
    std::atomic<bool> on_io_thread{false};
    const auto io_id = io.get_id();
    sc.register_session([&]() {
        on_strand = strand.running_in_this_thread();
        on_io_thread = std::this_thread::get_id() == io_id;
        ran = true;
    }, strand);
    sc.force_close_remaining();  // from this (non-io) thread
    for (int i = 0; i < 400 && !ran; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    work.reset();
    io.join();
    REQUIRE(ran.load());
    REQUIRE(on_strand.load());
    REQUIRE(on_io_thread.load());
    REQUIRE_EQ(sc.active_count(), 0u);
}

TEST_CASE("ShutdownCoordinator skips a queued close once the session unregistered") {
    ShutdownCoordinator sc;
    net::io_context ioc;
    int calls = 0;
    const std::size_t id = sc.register_session([&]() { ++calls; }, ioc.get_executor());
    sc.force_close_remaining();  // queued: the io_context is not running yet
    sc.unregister_session(id);   // the connection ended (and freed its socket) first
    ioc.run();
    REQUIRE_EQ(calls, 0);

    const std::size_t other = sc.register_session([&]() { ++calls; }, ioc.get_executor());
    sc.force_close_remaining();
    ioc.restart();
    ioc.run();
    sc.unregister_session(other);
    REQUIRE_EQ(calls, 1);
}

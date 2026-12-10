// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/session_manager.hpp"

#include <thread>

TEST_CASE("SessionManager creates sessions with unique visible-ASCII ids") {
    SessionManager sm;
    std::string id1 = sm.create_session("2025-03-26", json::object());
    std::string id2 = sm.create_session("2025-03-26", json::object());

    REQUIRE_FALSE(id1.empty());
    REQUIRE(id1 != id2);
    REQUIRE_EQ(sm.active_session_count(), 2u);
}

TEST_CASE("SessionManager validate_and_touch accepts a freshly created session") {
    SessionManager sm;
    std::string id = sm.create_session("2025-03-26", json::object());
    REQUIRE(sm.validate_and_touch(id));
}

TEST_CASE("SessionManager validate_and_touch rejects unknown session") {
    SessionManager sm;
    REQUIRE_FALSE(sm.validate_and_touch("deadbeefdeadbeefdeadbeefdeadbeef"));
}

TEST_CASE("SessionManager validate_and_touch rejects empty id") {
    SessionManager sm;
    REQUIRE_FALSE(sm.validate_and_touch(""));
}

TEST_CASE("SessionManager validate_and_touch rejects ids with invisible characters") {
    SessionManager sm;
    // Per MCP spec, Mcp-Session-Id must only contain visible ASCII (0x21-0x7E).
    REQUIRE_FALSE(sm.validate_and_touch("has space"));
    REQUIRE_FALSE(sm.validate_and_touch(std::string("has\ttab")));
}

TEST_CASE("SessionManager terminate_session removes it and reports success once") {
    SessionManager sm;
    std::string id = sm.create_session("2025-03-26", json::object());
    REQUIRE_EQ(sm.active_session_count(), 1u);

    REQUIRE(sm.terminate_session(id));
    REQUIRE_EQ(sm.active_session_count(), 0u);

    // Terminating again should report failure (already gone).
    REQUIRE_FALSE(sm.terminate_session(id));
}

TEST_CASE("SessionManager mark_initialized does not throw for unknown id") {
    SessionManager sm;
    // Should be a safe no-op rather than throwing/crashing.
    sm.mark_initialized("nonexistent-session-id");
    REQUIRE_EQ(sm.active_session_count(), 0u);
}

TEST_CASE("SessionManager expires sessions past their TTL") {
    // Use a zero-second TTL so the very next prune pass (triggered by any
    // subsequent create/validate call) evicts the session immediately.
    SessionManager sm(std::chrono::seconds(0));
    std::string id = sm.create_session("2025-03-26", json::object());

    // A short sleep ensures "now" strictly exceeds the zero-second TTL
    // window relative to creation time.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    // Triggers prune_expired_locked() internally.
    REQUIRE_FALSE(sm.validate_and_touch(id));
}

// Public-deployment limits (MCP_MAX_SESSIONS).

TEST_CASE("SessionManager refuses new sessions when full") {
    SessionManager sm(std::chrono::minutes(30), /*max_sessions=*/2);
    REQUIRE(!sm.create_session("2025-03-26", json::object()).empty());
    std::string second = sm.create_session("2025-03-26", json::object());
    REQUIRE(!second.empty());
    REQUIRE(sm.create_session("2025-03-26", json::object()).empty());  // full
    REQUIRE(sm.terminate_session(second));
    REQUIRE(!sm.create_session("2025-03-26", json::object()).empty());  // room again
    REQUIRE_EQ(sm.active_session_count(), 2u);
}

TEST_CASE("SessionManager: expired sessions free up room") {
    SessionManager sm(std::chrono::seconds(0), /*max_sessions=*/1);
    REQUIRE(!sm.create_session("2025-03-26", json::object()).empty());
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(!sm.create_session("2025-03-26", json::object()).empty());  // old one pruned
}

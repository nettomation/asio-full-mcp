// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "server_state.hpp"

// ============================================================================
// The HTTP transport on an acceptor the caller owns
//
// run_server() (run_server.hpp) opens the acceptor, the TLS context and the
// io_context itself. An application or test that runs the server inside its
// own io_context (e.g. on 127.0.0.1 port 0 in a test, see
// asio_full_mcp/testing/oauth_test_helpers.hpp: LoopbackServer) spawns
// listen_loop() on its acceptor instead:
//
//   net::co_spawn(ioc, listen_loop(acceptor, state, nullptr), net::detached);
//
// It serves Streamable HTTP at /mcp, WebSocket upgrades, the OAuth endpoints
// and plugin pages, as run_server() does. To stop it, begin the state's
// graceful shutdown (state.shutdown) and close the acceptor.
// ============================================================================

// Accepts incoming TCP connections and dispatches plaintext or TLS HTTP
// sessions depending on whether ssl_ctx is non-null.
net::awaitable<void> listen_loop(
    tcp::acceptor& acceptor,
    McpServerState& state,
    ssl::context* ssl_ctx
);

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/dispatch.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// ============================================================================
// Test servers and requests for plugin tests (target asio_full_mcp::testing)
//
//   auto state = asio_full_mcp::testing::make_server();  // every linked plugin
//   json r = asio_full_mcp::testing::dispatch(*state, {{"jsonrpc", "2.0"}, {"id", 1},
//       {"method", "tools/call"}, {"params", {{"name", "hello"}, {"arguments", {{"name", "x"}}}}}});
//
// Public API only, like the plugins themselves.
// ============================================================================

namespace asio_full_mcp::testing {

// A server built from the plugins linked into the test binary, as
// run_server() builds it, except the plugins named in `disabled` (the names
// given to REGISTER_MCP_PLUGIN). MCP_DISABLED_PLUGINS is not read, so the
// environment can't change what a test sees.
inline std::shared_ptr<McpServerState> make_server(const std::vector<std::string>& disabled = {}) {
    auto state = std::make_shared<McpServerState>();
    state->wire_list_changed_notifications();
    PluginRegistry::instance().apply_enabled(*state, disabled);
    return state;
}

// What a transport passes along with a request (all optional; see
// asio_full_mcp/dispatch.hpp).
struct DispatchOptions {
    std::string session_id = {};
    std::string bearer_token = {};
    ToolContext::ProgressCallback progress = nullptr;
    ToolContext::ElicitCallback elicit = nullptr;
    ToolContext::LogCallback log = nullptr;
    ToolContext::ClientRequestCallback client_request = nullptr;
};

// Runs one JSON-RPC request through the dispatcher on a private io_context
// and returns the whole response (result or error).
inline json dispatch(const McpServerState& state, const json& request, DispatchOptions options = {}) {
    net::io_context ioc;
    json out;
    net::co_spawn(ioc,
                  dispatch_mcp_request(request, state, std::move(options.progress), std::move(options.session_id),
                                       std::move(options.bearer_token), std::move(options.elicit),
                                       std::move(options.log), std::move(options.client_request)),
                  [&out](std::exception_ptr e, json r) {
                      if (e) std::rethrow_exception(e);
                      out = std::move(r);
                  });
    ioc.run();
    return out;
}

}  // namespace asio_full_mcp::testing

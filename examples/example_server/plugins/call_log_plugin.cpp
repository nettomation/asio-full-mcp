// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/env.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

#include <chrono>
#include <iostream>

// ============================================================================
// Plugin: "call_log" tool-call middleware
//
// With CALL_LOG=1 in the environment, logs every tool call to stderr:
// tool name, duration and whether it returned an error. Shows
// ToolRegistry::add_middleware(); without CALL_LOG nothing is added.
// ============================================================================

namespace {

void register_call_log(McpServerState& state) {
    if (!env_flag("CALL_LOG")) return;
    state.tools.add_middleware(
        [](ToolCallInfo call, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
            const std::string name = call.name();
            const auto start = std::chrono::steady_clock::now();
            json result = co_await next(std::move(call), ctx);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            std::cerr << "[call_log] " << name << " " << ms << " ms"
                      << (result.is_object() && result.value("isError", false) ? " (error)" : "") << "\n";
            co_return result;
        });
}

} // namespace

REGISTER_MCP_PLUGIN("call_log", register_call_log);

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: "multiply" tool
//
// Simple synchronous example tool that multiplies two numbers.
// ============================================================================

namespace {

void register_multiply_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "multiply",
        .description = "Multiplies two numbers immediately",
        .input_schema = {
            {"type", "object"},
            {"properties", {
                {"a", {{"type", "number"}, {"description", "First operand"}}},
                {"b", {{"type", "number"}, {"description", "Second operand"}}}
            }},
            {"required", json::array({"a", "b"})}
        },
        .handler = [](const json& args, const ToolContext&) -> net::awaitable<json> {
            double a = args.value("a", 0.0);
            double b = args.value("b", 0.0);
            co_return ToolRegistry::make_text_result(std::to_string(a * b));
        },
        .annotations = {.title = "Multiply two numbers", .read_only = true, .destructive = false, .idempotent = true, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("multiply", register_multiply_tool);

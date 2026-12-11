// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/typed_args.hpp"

// ============================================================================
// Plugin: "multiply" tool
//
// Simple synchronous example tool that multiplies two numbers. Its arguments
// are a C++ struct (typed tool arguments, typed_args.hpp): the inputSchema is
// generated from it and the handler gets the parsed struct.
// ============================================================================

namespace {

struct MultiplyArgs {
    double a = 0;
    double b = 0;
};
ASIO_FULL_MCP_ARGS(MultiplyArgs, (a, "First operand"), (b, "Second operand"))

void register_multiply_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "multiply",
        .description = "Multiplies two numbers immediately",
        .input_schema = asio_full_mcp::schema_of<MultiplyArgs>(),
        .handler = asio_full_mcp::typed_handler<MultiplyArgs>(
            [](const MultiplyArgs& args, const ToolContext&) -> net::awaitable<json> {
                co_return ToolRegistry::make_text_result(std::to_string(args.a * args.b));
            }),
        .annotations = {.title = "Multiply two numbers", .read_only = true, .destructive = false, .idempotent = true, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("multiply", register_multiply_tool);

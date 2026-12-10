// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: "greet_me" tool
//
// Example of asking the user (ctx.elicit): the tool asks for their name
// through the client, then greets them. 2025-11-25 sessions get an
// elicitation/create mid-call; 2026-07-28 requests get an
// InputRequiredResult and the retry brings the name. Clients without
// elicitation support get "unsupported" right away, and the tool says so.
// ============================================================================

namespace {

void register_greet_me_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "greet_me",
        .description = "Asks the user for their name (MCP elicitation) and greets them",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            const json schema = {
                {"type", "object"},
                {"properties", {{"name", {{"type", "string"}, {"title", "Your name"}, {"maxLength", 60}}}}},
                {"required", json::array({"name"})}
            };
            ElicitResult answer = co_await ctx.elicit("What is your name?", schema);
            if (answer.action == "unsupported") {
                co_return ToolRegistry::make_text_result("This client can't ask the user questions (no elicitation support).", true);
            }
            if (!answer.accepted()) {
                co_return ToolRegistry::make_text_result("The user did not answer (" + answer.action + ").");
            }
            co_return ToolRegistry::make_text_result("Hello, " + answer.content["name"].get<std::string>() + "!");
        },
        .annotations = {.title = "Greet me (elicitation demo)", .read_only = true, .destructive = false, .idempotent = false, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("greet_me", register_greet_me_tool);

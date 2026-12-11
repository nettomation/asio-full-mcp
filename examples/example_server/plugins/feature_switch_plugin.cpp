// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/env.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: "feature_switch" (runtime tool switch)
//
// With FEATURE_SWITCH_DEMO=1 in the environment, registers a `beta_report`
// tool and a `set_beta_report` tool that switches it off and on for the
// whole server through the ToolHandle register_tool() returned. Each switch
// sends notifications/tools/list_changed. Without the variable nothing is
// registered.
// ============================================================================

namespace {

void register_feature_switch(McpServerState& state) {
    if (!env_flag("FEATURE_SWITCH_DEMO")) return;
    ToolHandle beta = state.tools.register_tool({
        .name = "beta_report",
        .description = "A feature that can be switched off at runtime",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("Beta report: all good.");
        }
    });
    state.tools.register_tool({
        .name = "set_beta_report",
        .description = "Switches the beta_report tool on or off for all clients",
        .input_schema = {{"type", "object"},
                         {"properties", {{"enabled", {{"type", "boolean"}}}}},
                         {"required", {"enabled"}}},
        .handler = [beta](const json& args, const ToolContext&) -> net::awaitable<json> {
            const bool on = args.at("enabled").get<bool>();
            const bool changed = on ? beta.enable() : beta.disable();
            co_return ToolRegistry::make_text_result(std::string("beta_report is ") + (on ? "on" : "off") +
                                                     (changed ? "" : " (unchanged)"));
        }
    });
}

} // namespace

REGISTER_MCP_PLUGIN("feature_switch", register_feature_switch);

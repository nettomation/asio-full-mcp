// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: "slow_countdown" tool
//
// Example streaming tool that runs a multi-step async task and reports
// progress via ctx.report_progress(), demonstrating the streams_progress
// pathway (chunked SSE over HTTP, extra JSON lines over stdio, extra text
// frames over WebSocket). Progress is sent only when the request carries
// params._meta.progressToken; without one the countdown runs silently.
// ============================================================================

namespace {

void register_slow_countdown_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "slow_countdown",
        .description = "Runs a multi-step async task and streams progress notifications",
        .input_schema = {
            {"type", "object"},
            {"properties", {
                {"steps", {{"type", "integer"}, {"minimum", 1}, {"maximum", 20}}}
            }},
            {"required", json::array({"steps"})}
        },
        .streams_progress = true,
        .handler = [](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
            int steps = std::clamp(args.value("steps", 3), 1, 20);
            net::steady_timer timer(co_await net::this_coro::executor);

            for (int i = 1; i <= steps; ++i) {
                if (ctx.is_shutting_down()) {
                    co_return ToolRegistry::make_text_result(
                        "Aborted at step " + std::to_string(i) + " due to server shutdown.",
                        true
                    );
                }

                timer.expires_after(std::chrono::seconds(1));
                boost::system::error_code ec;
                co_await timer.async_wait(net::redirect_error(net::use_awaitable, ec));
                if (ec || ctx.is_shutting_down()) {
                    co_return ToolRegistry::make_text_result("Countdown interrupted by shutdown.", true);
                }

                co_await ctx.report_progress(
                    static_cast<double>(i),
                    static_cast<double>(steps),
                    "Completed step " + std::to_string(i) + " of " + std::to_string(steps)
                );
            }

            co_return ToolRegistry::make_text_result(
                "Finished " + std::to_string(steps) + " async steps!"
            );
        },
        .annotations = {.title = "Slow countdown (progress demo)", .read_only = true, .destructive = false, .idempotent = true, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("slow_countdown", register_slow_countdown_tool);

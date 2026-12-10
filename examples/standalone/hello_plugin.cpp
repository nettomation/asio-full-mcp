// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

// A one-tool plugin: "hello" greets whoever is named in its argument.
#include <asio_full_mcp/plugin_registry.hpp>
#include <asio_full_mcp/server_state.hpp>

namespace {

void register_hello(McpServerState& state) {
    state.tools.register_tool({
        .name = "hello",
        .description = "Returns a greeting for the given name",
        .input_schema = {
            {"type", "object"},
            {"properties", {
                {"name", {{"type", "string"}, {"description", "Who to greet"}}}
            }},
            {"required", json::array({"name"})}
        },
        .handler = [](const json& args, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("Hello, " + args.value("name", std::string("world")) + "!");
        },
        .annotations = {.title = "Say hello", .read_only = true, .destructive = false, .idempotent = true, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("hello", register_hello);

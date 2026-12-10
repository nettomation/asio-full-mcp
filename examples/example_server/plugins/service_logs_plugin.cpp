// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: service logs resource template + diagnose_service prompt
//
// Registers the "logs://service/{service_name}" resource template and the
// "diagnose_service" prompt that reads from it. Kept together since the
// prompt depends on the resource template's URI scheme.
// ============================================================================

namespace {

void register_service_logs(McpServerState& state) {
    state.resources.register_template({
        .uri_template = "logs://service/{service_name}",
        .name = "Service Logs",
        .description = "Recent diagnostic log lines for a given service name",
        .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables& vars) -> net::awaitable<std::optional<ResourceContent>> {
            auto it = vars.find("service_name");
            std::string service = (it != vars.end()) ? it->second : "unknown";
            std::string body =
                "[INFO] Service '" + service + "' initialized\n"
                "[INFO] Health check passed for '" + service + "'\n";
            co_return ResourceContent::from_text(uri, "text/plain", std::move(body));
        }
    });

    state.prompts.register_prompt({
        .name = "diagnose_service",
        .description = "Generates a structured troubleshooting prompt for a target service",
        .arguments = {
            {.name = "service_name", .description = "Name of the service to inspect", .required = true},
            {.name = "symptom", .description = "Observed error or latency symptom", .required = false}
        },
        .handler = [&state](const PromptArgumentsMap& args, const ToolContext&) -> net::awaitable<PromptResult> {
            std::string service = args.at("service_name");
            auto symptom_it = args.find("symptom");
            std::string symptom = (symptom_it != args.end() && !symptom_it->second.empty())
                ? symptom_it->second
                : "general health check";

            std::string log_uri = "logs://service/" + service;
            auto log_content = co_await state.resources.read(log_uri);

            PromptResult result;
            result.description = "Diagnostic workflow for service: " + service;
            result.messages.push_back(PromptMessage::user_text(
                "Please diagnose service '" + service + "' regarding: " + symptom + "."
            ));
            if (log_content) {
                result.messages.push_back(PromptMessage::user_resource(*log_content));
            }
            co_return result;
        }
    });
}

} // namespace

REGISTER_MCP_PLUGIN("service_logs", register_service_logs);

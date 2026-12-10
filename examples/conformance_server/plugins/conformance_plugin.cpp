// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Plugin: "conformance" - fixtures for the official MCP conformance suite
//
// The tools, resources and prompts the suite (@modelcontextprotocol/
// conformance, server scenarios) calls by name: test_simple_text,
// test://static-text, test_simple_prompt, ... Names, arguments and texts
// follow the suite's scenario descriptions and its reference
// "everything server". Built only into mcp_conformance_server (never into
// another binary, never installed); see docs/testing.md and the CI
// conformance job.
//
// Fixtures for features the core does not have yet would be listed in
// ../expected-failures-*.yml and added together with those features.
// ============================================================================

namespace {

// A 1x1 red PNG and a minimal WAV file, as in the suite's reference server.
constexpr const char* kTestImageBase64 =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg==";
constexpr const char* kTestAudioBase64 = "UklGRiYAAABXQVZFZm10IBAAAAABAAEAQB8AAAB9AAACABAAZGF0YQIAAAA=";

const json kNoArguments = {{"type", "object"}, {"properties", json::object()}};

json text_content(std::string text) { return {{"type", "text"}, {"text", std::move(text)}}; }

json image_content() { return {{"type", "image"}, {"data", kTestImageBase64}, {"mimeType", "image/png"}}; }

json content_result(json content) { return {{"content", std::move(content)}}; }

// "Elicitation completed: action=accept, content={...}" (the reference
// server's wording; content is {} unless the user accepted).
std::string elicitation_summary(const std::string& prefix, const ElicitResult& answer) {
    return prefix + "action=" + answer.action + ", content=" + answer.content.dump();
}

net::awaitable<void> sleep_ms(int ms) {
    net::steady_timer timer(co_await net::this_coro::executor, std::chrono::milliseconds(ms));
    boost::system::error_code ec;
    co_await timer.async_wait(net::redirect_error(net::use_awaitable, ec));
}

// One string-field question, e.g. {"name": string} required.
json one_string_field(const std::string& field) {
    return {{"type", "object"},
            {"properties", {{field, {{"type", "string"}}}}},
            {"required", json::array({field})}};
}

// CreateMessageRequest params with one user text message.
json sampling_params(const std::string& text, int max_tokens) {
    return {{"messages", json::array({{{"role", "user"}, {"content", {{"type", "text"}, {"text", text}}}}})},
            {"maxTokens", max_tokens}};
}

// The text of an accepted sampling answer (CreateMessageResult), "" if none.
std::string sampled_text(const InputResult& answer) {
    const json& content = answer.content.contains("content") ? answer.content.at("content") : answer.content;
    if (content.is_object() && content.value("type", "") == "text") return content.value("text", "");
    return "";
}

// The root URIs of an accepted roots/list answer, comma-separated.
std::string root_uris(const InputResult& answer) {
    std::string out;
    for (const auto& root : answer.content.value("roots", json::array())) {
        if (root.is_object()) out += (out.empty() ? "" : ", ") + root.value("uri", std::string());
    }
    return out;
}

const json kConfirmSchema = {{"type", "object"},
                             {"properties", {{"ok", {{"type", "boolean"}}}}},
                             {"required", json::array({"ok"})}};

// The JSON Schema 2020-12 input schema of the suite's json-schema-2020-12
// scenario (SEP-1613, SEP-2106): tools/list must return it verbatim.
json json_schema_2020_12() {
    return json::parse(R"({
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "type": "object",
        "$defs": {
            "address": {
                "$anchor": "addressDef",
                "type": "object",
                "properties": {"street": {"type": "string"}, "city": {"type": "string"}}
            }
        },
        "properties": {
            "name": {"type": "string"},
            "address": {"$ref": "#/$defs/address"},
            "contactMethod": {"type": "string", "enum": ["phone", "email"]},
            "phone": {"type": "string"},
            "email": {"type": "string"}
        },
        "allOf": [{"anyOf": [{"required": ["phone"]}, {"required": ["email"]}]}],
        "if": {"properties": {"contactMethod": {"const": "phone"}}, "required": ["contactMethod"]},
        "then": {"required": ["phone"]},
        "else": {"required": ["email"]},
        "additionalProperties": false
    })");
}

void register_content_tools(McpServerState& state) {
    state.tools.register_tool({
        .name = "test_simple_text",
        .description = "Tests simple text content response",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("This is a simple text response for testing.");
        }
    });

    state.tools.register_tool({
        .name = "test_image_content",
        .description = "Tests image content response",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return content_result(json::array({image_content()}));
        }
    });

    state.tools.register_tool({
        .name = "test_audio_content",
        .description = "Tests audio content response",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return content_result(json::array({
                {{"type", "audio"}, {"data", kTestAudioBase64}, {"mimeType", "audio/wav"}}}));
        }
    });

    state.tools.register_tool({
        .name = "test_embedded_resource",
        .description = "Tests embedded resource content response",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return content_result(json::array({
                {{"type", "resource"},
                 {"resource", ResourceContent::from_text("test://embedded-resource", "text/plain",
                                                         "This is an embedded resource content.").to_json()}}}));
        }
    });

    state.tools.register_tool({
        .name = "test_multiple_content_types",
        .description = "Tests response with multiple content types (text, image, resource)",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            const json resource_json = {{"test", "data"}, {"value", 123}};
            co_return content_result(json::array({
                text_content("Multiple content types test:"),
                image_content(),
                {{"type", "resource"},
                 {"resource", ResourceContent::from_text("test://mixed-content-resource", "application/json",
                                                         resource_json.dump()).to_json()}}}));
        }
    });

    state.tools.register_tool({
        .name = "test_error_handling",
        .description = "Tests error response handling",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("This tool intentionally returns an error for testing", true);
        }
    });

    // Progress 0, 50, 100 of 100, ~50 ms apart, sent with the request's
    // _meta.progressToken (none without a token).
    state.tools.register_tool({
        .name = "test_tool_with_progress",
        .description = "Tests tool that reports progress notifications",
        .input_schema = kNoArguments,
        .streams_progress = true,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            for (int step : {0, 50, 100}) {
                if (step > 0) co_await sleep_ms(50);
                co_await ctx.report_progress(step, 100,
                                             "Completed step " + std::to_string(step) + " of 100");
            }
            co_return ToolRegistry::make_text_result("Progress test completed");
        }
    });

    // Three info log messages ~50 ms apart (2025-11-25 scenario
    // tools-call-with-logging; the client sends logging/setLevel first).
    state.tools.register_tool({
        .name = "test_tool_with_logging",
        .description = "Tests tool that emits log messages during execution",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            co_await ctx.log(LogLevel::info, "Tool execution started");
            co_await sleep_ms(50);
            co_await ctx.log(LogLevel::info, "Tool processing data");
            co_await sleep_ms(50);
            co_await ctx.log(LogLevel::info, "Tool execution completed");
            co_return ToolRegistry::make_text_result("Tool with logging executed successfully");
        }
    });

    // Always logs; ctx.log() drops the message unless the request asked for a
    // log level (2026-07-28 check "no notifications/message without _meta
    // logLevel").
    state.tools.register_tool({
        .name = "test_logging_tool",
        .description = "Tests that no log notifications are sent without a requested log level",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            co_await ctx.log(LogLevel::info, "Diagnostic trace logging activated");
            co_return ToolRegistry::make_text_result("Logging evaluated");
        }
    });

    state.tools.register_tool({
        .name = "json_schema_2020_12_tool",
        .description = "Tool with JSON Schema 2020-12 features for conformance testing (SEP-1613)",
        .input_schema = json_schema_2020_12(),
        .handler = [](const json& args, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("JSON Schema 2020-12 tool called with: " + args.dump());
        }
    });

    // Requires the sampling client capability: a client that does not
    // declare it gets MissingRequiredClientCapabilityError (-32021, HTTP 400
    // for 2026-07-28) before the handler runs.
    state.tools.register_tool({
        .name = "test_missing_capability",
        .description = "Test tool requiring sampling",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("Success");
        },
        .required_client_capabilities = {{"sampling", json::object()}}
    });
}

// Questions to the user (ctx.elicit): elicitation/create for 2025-11-25
// sessions, an InputRequiredResult for 2026-07-28 requests.
void register_elicitation_tools(McpServerState& state) {
    state.tools.register_tool({
        .name = "test_elicitation",
        .description = "Tests server-initiated elicitation (user input request)",
        .input_schema = {
            {"type", "object"},
            {"properties", {{"message", {{"type", "string"}, {"description", "The message to show the user"}}}}},
            {"required", json::array({"message"})}
        },
        .handler = [](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
            const json schema = {
                {"type", "object"},
                {"properties", {
                    {"username", {{"type", "string"}, {"description", "User's response"}}},
                    {"email", {{"type", "string"}, {"description", "User's email address"}}}
                }},
                {"required", json::array({"username", "email"})}
            };
            ElicitResult answer = co_await ctx.elicit(args["message"].get<std::string>(), schema);
            co_return ToolRegistry::make_text_result(elicitation_summary("User response: ", answer));
        }
    });

    state.tools.register_tool({
        .name = "test_elicitation_sep1034_defaults",
        .description = "Tests elicitation with default values per SEP-1034",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            const json schema = {
                {"type", "object"},
                {"properties", {
                    {"name", {{"type", "string"}, {"description", "User name"}, {"default", "John Doe"}}},
                    {"age", {{"type", "integer"}, {"description", "User age"}, {"default", 30}}},
                    {"score", {{"type", "number"}, {"description", "User score"}, {"default", 95.5}}},
                    {"status", {{"type", "string"}, {"description", "User status"},
                                {"enum", {"active", "inactive", "pending"}}, {"default", "active"}}},
                    {"verified", {{"type", "boolean"}, {"description", "Verification status"}, {"default", true}}}
                }},
                {"required", json::array()}
            };
            ElicitResult answer = co_await ctx.elicit("Please review and update the form fields with defaults", schema);
            co_return ToolRegistry::make_text_result(elicitation_summary("Elicitation completed: ", answer));
        }
    });

    state.tools.register_tool({
        .name = "test_elicitation_sep1330_enums",
        .description = "Tests elicitation with enum schema improvements per SEP-1330",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            auto titled = [](const std::string& word) {
                return json::array({{{"const", "value1"}, {"title", "First " + word}},
                                    {{"const", "value2"}, {"title", "Second " + word}},
                                    {{"const", "value3"}, {"title", "Third " + word}}});
            };
            const json options = {"option1", "option2", "option3"};
            const json schema = {
                {"type", "object"},
                {"properties", {
                    {"untitledSingle", {{"type", "string"}, {"description", "Select one option"}, {"enum", options}}},
                    {"titledSingle", {{"type", "string"}, {"description", "Select one option with titles"},
                                      {"oneOf", titled("Option")}}},
                    {"legacyEnum", {{"type", "string"}, {"description", "Select one option (legacy)"},
                                    {"enum", {"opt1", "opt2", "opt3"}},
                                    {"enumNames", {"Option One", "Option Two", "Option Three"}}}},
                    {"untitledMulti", {{"type", "array"}, {"description", "Select multiple options"},
                                       {"minItems", 1}, {"maxItems", 3},
                                       {"items", {{"type", "string"}, {"enum", options}}}}},
                    {"titledMulti", {{"type", "array"}, {"description", "Select multiple options with titles"},
                                     {"minItems", 1}, {"maxItems", 3},
                                     {"items", {{"anyOf", titled("Choice")}}}}}
                }},
                {"required", json::array()}
            };
            ElicitResult answer = co_await ctx.elicit("Please select options from the enum fields", schema);
            co_return ToolRegistry::make_text_result(elicitation_summary("Elicitation completed: ", answer));
        }
    });

    // 2026-07-28 input-required-result scenarios, with the input keys the
    // suite answers under ("user_name", "confirm", "step1", ...).
    // The suite also answers "user_name" up front, without being asked
    // (ignore-extra-params), hence require_asked = false there.
    state.tools.register_tool({
        .name = "test_input_required_result_elicitation",
        .description = "Asks for the user's name (InputRequiredResult in 2026-07-28) and greets them",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            InputRequest question = InputRequest::elicitation("What is your name?", one_string_field("name"), "user_name");
            question.require_asked = false;
            std::vector<InputRequest> one;
            one.push_back(std::move(question));
            ElicitResult answer = (co_await ctx.ask(std::move(one))).at(0);
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("No name given (" + answer.action + ").");
            co_return ToolRegistry::make_text_result("Hello, " + answer.content["name"].get<std::string>() + "!");
        }
    });

    state.tools.register_tool({
        .name = "test_input_required_result_request_state",
        .description = "Asks for a confirmation; the retry's requestState is verified by the library",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            ElicitResult answer = co_await ctx.elicit("Please confirm", kConfirmSchema, "confirm");
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("Not confirmed (" + answer.action + ").");
            co_return ToolRegistry::make_text_result("state-ok: requestState validated");
        }
    });

    state.tools.register_tool({
        .name = "test_input_required_result_multi_round",
        .description = "Asks two questions in two rounds (name, then favourite colour)",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            ElicitResult name = co_await ctx.elicit("Step 1: What is your name?", one_string_field("name"), "step1");
            if (!name.accepted()) co_return ToolRegistry::make_text_result("No name given (" + name.action + ").");
            ElicitResult color = co_await ctx.elicit("Step 2: What is your favorite color?", one_string_field("color"), "step2");
            if (!color.accepted()) co_return ToolRegistry::make_text_result("No colour given (" + color.action + ").");
            co_return ToolRegistry::make_text_result("Multi-round complete for " + name.content["name"].get<std::string>() +
                                                     " who likes " + color.content["color"].get<std::string>());
        }
    });

    state.tools.register_tool({
        .name = "test_input_required_result_tampered_state",
        .description = "Asks for a confirmation; a modified requestState is rejected (-32602)",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            ElicitResult answer = co_await ctx.elicit("Please confirm", kConfirmSchema, "confirm");
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("Not confirmed (" + answer.action + ").");
            co_return ToolRegistry::make_text_result("integrity-ok: state verified");
        }
    });

    // tools-call-sampling (2025-11-25): sampling/createMessage sent to the
    // client mid-call; under 2026-07-28 the same call is an input request.
    state.tools.register_tool({
        .name = "test_sampling",
        .description = "Tests server-initiated sampling (LLM completion request)",
        .input_schema = {
            {"type", "object"},
            {"properties", {{"prompt", {{"type", "string"}, {"description", "The prompt to send to the LLM"}}}}},
            {"required", json::array({"prompt"})}
        },
        .handler = [](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
            if (!ctx.can_ask(kSamplingMethod)) {
                co_return ToolRegistry::make_text_result("The client does not support sampling.", true);
            }
            InputResult answer = co_await ctx.sample(sampling_params(args["prompt"].get<std::string>(), 100));
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("No sampling result (" + answer.action + ").");
            co_return ToolRegistry::make_text_result("LLM response: " + sampled_text(answer));
        }
    });

    state.tools.register_tool({
        .name = "test_input_required_result_sampling",
        .description = "Asks the client's LLM for the capital of France (sampling input request)",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            InputResult answer = co_await ctx.sample(sampling_params("What is the capital of France?", 100),
                                                     "capital_question");
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("No sampling result (" + answer.action + ").");
            co_return ToolRegistry::make_text_result("Sampling result: " + sampled_text(answer));
        }
    });

    state.tools.register_tool({
        .name = "test_input_required_result_list_roots",
        .description = "Asks the client for its roots (roots/list input request)",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            InputResult answer = co_await ctx.list_roots("client_roots");
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("No roots (" + answer.action + ").");
            co_return ToolRegistry::make_text_result("Client roots: " + root_uris(answer));
        }
    });

    state.tools.register_tool({
        .name = "test_input_required_result_multiple_inputs",
        .description = "Asks for a name, a sampled greeting and the roots in one round",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            std::vector<InputRequest> questions;
            questions.push_back(InputRequest::elicitation("What is your name?", one_string_field("name"), "user_name"));
            questions.push_back(InputRequest::sampling(sampling_params("Generate a greeting", 50), "greeting"));
            questions.push_back(InputRequest::roots("client_roots"));
            const std::vector<InputResult> answers = co_await ctx.ask(std::move(questions));
            for (const auto& answer : answers) {
                if (!answer.accepted()) co_return ToolRegistry::make_text_result("Not all inputs given (" + answer.action + ").");
            }
            co_return ToolRegistry::make_text_result("Name: " + answers[0].content.value("name", std::string()) +
                                                     ", greeting: " + sampled_text(answers[1]) +
                                                     ", roots: " + root_uris(answers[2]));
        }
    });

    // Asks only what this request's client capabilities allow (ctx.can_ask);
    // the library would leave the others out of inputRequests anyway.
    state.tools.register_tool({
        .name = "test_input_required_result_capabilities",
        .description = "Asks by elicitation and/or sampling, whichever the client declared",
        .input_schema = kNoArguments,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            std::vector<InputRequest> questions;
            if (ctx.can_ask(kElicitationMethod)) {
                questions.push_back(InputRequest::elicitation("What is your name?", one_string_field("name"), "user_name"));
            }
            if (ctx.can_ask(kSamplingMethod)) {
                questions.push_back(InputRequest::sampling(sampling_params("What is the capital of France?", 100),
                                                           "capital_question"));
            }
            if (questions.empty()) co_return ToolRegistry::make_text_result("The client can't be asked anything.");
            std::string summary;
            for (const auto& answer : co_await ctx.ask(std::move(questions))) {
                if (!answer.accepted()) co_return ToolRegistry::make_text_result("Not answered (" + answer.action + ").");
                summary += (summary.empty() ? "" : ", ") + answer.content.dump();
            }
            co_return ToolRegistry::make_text_result("Answers: " + summary);
        }
    });

    // A streamed call (progress) that asks a question: 2026-07-28 must
    // answer with an InputRequiredResult, never an independent
    // elicitation/create request on the response stream.
    state.tools.register_tool({
        .name = "test_streaming_elicitation",
        .description = "Streams progress, then asks for a confirmation",
        .input_schema = kNoArguments,
        .streams_progress = true,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            co_await ctx.report_progress(50, 100, "Halfway, asking for a confirmation");
            ElicitResult answer = co_await ctx.elicit("Please confirm", kConfirmSchema);
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("Not confirmed (" + answer.action + ").");
            co_return ToolRegistry::make_text_result("Streaming complete");
        }
    });
}

void register_resources(McpServerState& state) {
    auto fixed = [](ResourceContent content) {
        return [content = std::move(content)](const std::string&, const ResourceVariables&)
                   -> net::awaitable<std::optional<ResourceContent>> { co_return content; };
    };

    state.resources.register_resource({
        .uri = "test://static-text",
        .name = "Static Text Resource",
        .description = "A static text resource for testing",
        .mime_type = "text/plain",
        .reader = fixed(ResourceContent::from_text("test://static-text", "text/plain",
                                                   "This is the content of the static text resource."))
    });

    state.resources.register_resource({
        .uri = "test://static-binary",
        .name = "Static Binary Resource",
        .description = "A static binary resource (image) for testing",
        .mime_type = "image/png",
        .reader = fixed(ResourceContent::from_blob("test://static-binary", "image/png", kTestImageBase64))
    });

    // For resources/subscribe and resources/unsubscribe (2025-11-25).
    state.resources.register_resource({
        .uri = "test://watched-resource",
        .name = "Watched Resource",
        .description = "A resource for subscription tests",
        .mime_type = "text/plain",
        .reader = fixed(ResourceContent::from_text("test://watched-resource", "text/plain",
                                                   "Watched resource content"))
    });

    state.resources.register_template({
        .uri_template = "test://template/{id}/data",
        .name = "Resource Template",
        .description = "A resource template with parameter substitution",
        .mime_type = "application/json",
        .reader = [](const std::string& uri, const ResourceVariables& vars)
                      -> net::awaitable<std::optional<ResourceContent>> {
            const std::string id = vars.at("id");
            const json body = {{"id", id}, {"templateTest", true}, {"data", "Data for ID: " + id}};
            co_return ResourceContent::from_text(uri, "application/json", body.dump());
        },
        .completions = {{"id", complete_from({"123", "456", "789"})}}
    });
}

void register_prompts(McpServerState& state) {
    state.prompts.register_prompt({
        .name = "test_simple_prompt",
        .description = "A simple prompt without arguments",
        .arguments = {},
        .handler = [](const PromptArgumentsMap&, const ToolContext&) -> net::awaitable<PromptResult> {
            co_return PromptResult{.description = "", .messages = {PromptMessage::user_text("This is a simple prompt for testing.")}};
        }
    });

    state.prompts.register_prompt({
        .name = "test_prompt_with_arguments",
        .description = "A prompt with required arguments",
        // completion-complete asks for arg1 (value "test"); arg2 has no
        // suggestions (empty list).
        .arguments = {{.name = "arg1", .description = "First test argument", .required = true,
                       .completion = complete_from({"test", "test value", "testing"})},
                      {.name = "arg2", .description = "Second test argument", .required = true}},
        .handler = [](const PromptArgumentsMap& args, const ToolContext&) -> net::awaitable<PromptResult> {
            co_return PromptResult{.description = "", .messages = {PromptMessage::user_text(
                "Prompt with arguments: arg1='" + args.at("arg1") + "', arg2='" + args.at("arg2") + "'")}};
        }
    });

    state.prompts.register_prompt({
        .name = "test_prompt_with_embedded_resource",
        .description = "A prompt that includes an embedded resource",
        .arguments = {{.name = "resourceUri", .description = "URI of the resource to embed", .required = true}},
        .handler = [](const PromptArgumentsMap& args, const ToolContext&) -> net::awaitable<PromptResult> {
            co_return PromptResult{.description = "", .messages = {
                PromptMessage::user_resource(ResourceContent::from_text(
                    args.at("resourceUri"), "text/plain", "Embedded resource content for testing.")),
                PromptMessage::user_text("Please process the embedded resource above.")}};
        }
    });

    state.prompts.register_prompt({
        .name = "test_prompt_with_image",
        .description = "A prompt that includes image content",
        .arguments = {},
        .handler = [](const PromptArgumentsMap&, const ToolContext&) -> net::awaitable<PromptResult> {
            co_return PromptResult{.description = "", .messages = {
                PromptMessage{.role = "user", .content = image_content()},
                PromptMessage::user_text("Please analyze the image above.")}};
        }
    });
}

void register_input_required_prompt(McpServerState& state) {
    // input-required-result-non-tool-request: MRTR on prompts/get.
    state.prompts.register_prompt({
        .name = "test_input_required_result_prompt",
        .description = "A prompt that asks the user for context first (InputRequiredResult in 2026-07-28)",
        .arguments = {},
        .handler = [](const PromptArgumentsMap&, const ToolContext& ctx) -> net::awaitable<PromptResult> {
            ElicitResult answer = co_await ctx.elicit("What context should the prompt use?",
                                                      one_string_field("context"), "user_context");
            const std::string context = answer.accepted() ? answer.content.value("context", std::string()) : "none";
            co_return PromptResult{.description = "", .messages = {PromptMessage::user_text(
                "Answer using this context: " + context)}};
        }
    });
}

// Diagnostic hooks of the 2026-07-28 subscriptions/listen checks
// (server-stateless): "mutate" a list so open listen streams that asked for
// it get its list_changed notification. Like the reference server they only
// notify; the lists stay as they are.
void register_subscription_triggers(McpServerState& state) {
    state.tools.register_tool({
        .name = "test_trigger_tool_change",
        .description = "Sends notifications/tools/list_changed to subscribed clients",
        .input_schema = kNoArguments,
        .handler = [&state](const json&, const ToolContext&) -> net::awaitable<json> {
            state.notify_tools_list_changed();
            co_return ToolRegistry::make_text_result("Mutation triggered");
        }
    });

    state.tools.register_tool({
        .name = "test_trigger_prompt_change",
        .description = "Sends notifications/prompts/list_changed to subscribed clients",
        .input_schema = kNoArguments,
        .handler = [&state](const json&, const ToolContext&) -> net::awaitable<json> {
            state.notify_prompts_list_changed();
            co_return ToolRegistry::make_text_result("Mutation triggered");
        }
    });
}

void register_conformance_fixtures(McpServerState& state) {
    register_content_tools(state);
    register_subscription_triggers(state);
    register_elicitation_tools(state);
    register_resources(state);
    register_prompts(state);
    register_input_required_prompt(state);
}

} // namespace

REGISTER_MCP_PLUGIN("conformance", register_conformance_fixtures);

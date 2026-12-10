// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/server_state.hpp"

#include <set>

// The "conformance" fixture plugin (examples/conformance_server/plugins/):
// the exact names, contents and questions the official MCP conformance
// suite expects. This binary links only the core and that plugin, so the
// registries hold nothing else. Public API and asio_full_mcp::testing only,
// like an application's plugin tests.

namespace {

const json kFormCaps = {{"elicitation", {{"form", json::object()}}}};

std::shared_ptr<McpServerState> fixture_server() { return build_default_server(1, false, true); }

json rpc(const std::string& method, json params, int id = 1) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

json call(const std::string& tool, json args = json::object(), int id = 1) {
    return rpc("tools/call", {{"name", tool}, {"arguments", std::move(args)}}, id);
}

// A 2026-07-28 tools/call (capabilities in _meta, no session).
json modern_call(const std::string& tool, json extra = json::object(), json caps = kFormCaps, int id = 1) {
    json params = {{"name", tool}, {"arguments", json::object()}};
    params["_meta"] = {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                       {"io.modelcontextprotocol/clientCapabilities", std::move(caps)}};
    params.update(extra);
    return rpc("tools/call", std::move(params), id);
}

// Whole JSON-RPC response.
json dispatch(const McpServerState& state, const json& req, ToolContext::ProgressCallback progress = nullptr,
              ToolContext::ElicitCallback elicit = nullptr) {
    return asio_full_mcp::testing::dispatch(state, req, {.progress = std::move(progress), .elicit = std::move(elicit)});
}

json result_of(const McpServerState& state, const json& req) {
    json r = dispatch(state, req);
    REQUIRE(r.contains("result"));
    return r["result"];
}

std::string first_text(const json& result) {
    json r = result;
    return r["content"][0]["text"].get<std::string>();
}

// A 2025-11-25 style elicitation: records the question, answers `answer`.
struct FakeUser {
    ElicitResult answer;
    std::string message;
    json schema;
    int asked = 0;

    ToolContext::ElicitCallback callback() {
        return [this](std::string m, json s) -> net::awaitable<ElicitResult> {
            ++asked;
            message = std::move(m);
            schema = std::move(s);
            co_return answer;
        };
    }
};

// {key, request} of an InputRequiredResult with exactly one question.
std::pair<std::string, json> only_input_request(const json& result) {
    json r = result;
    REQUIRE_EQ(r.value("resultType", ""), std::string("input_required"));
    REQUIRE(r["requestState"].is_string());
    REQUIRE_EQ(r["inputRequests"].size(), std::size_t(1));
    auto it = r["inputRequests"].begin();
    return {it.key(), it.value()};
}

json retry(const json& asked, json content) {
    json r = asked;
    const auto [key, request] = only_input_request(r);
    return {{"inputResponses", {{key, {{"action", "accept"}, {"content", std::move(content)}}}}},
            {"requestState", r["requestState"]}};
}

const char* kRedPixel =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg==";

} // namespace

TEST_CASE("conformance plugin: lists exactly the suite's fixture tools, resources, template and prompts") {
    auto state = fixture_server();
    std::set<std::string> tools;
    for (const auto& t : state->tools.list_tools_json()) tools.insert(t["name"].get<std::string>());
    const std::set<std::string> expected_tools = {
        "test_simple_text", "test_image_content", "test_audio_content", "test_embedded_resource",
        "test_multiple_content_types", "test_error_handling", "test_tool_with_progress", "test_tool_with_logging",
        "test_logging_tool",
        "json_schema_2020_12_tool", "test_elicitation", "test_elicitation_sep1034_defaults",
        "test_elicitation_sep1330_enums", "test_input_required_result_elicitation",
        "test_input_required_result_request_state", "test_input_required_result_multi_round",
        "test_input_required_result_tampered_state", "test_streaming_elicitation", "test_missing_capability",
        "test_sampling", "test_input_required_result_sampling", "test_input_required_result_list_roots",
        "test_input_required_result_multiple_inputs", "test_input_required_result_capabilities",
        "test_trigger_tool_change", "test_trigger_prompt_change"};
    REQUIRE(tools == expected_tools);

    std::set<std::string> resources;
    for (const auto& r : state->resources.list_resources_json()) resources.insert(r["uri"].get<std::string>());
    const std::set<std::string> expected_resources = {"test://static-text", "test://static-binary", "test://watched-resource"};
    REQUIRE(resources == expected_resources);
    json templates = state->resources.list_templates_json();
    REQUIRE_EQ(templates.size(), std::size_t(1));
    REQUIRE_EQ(templates[0]["uriTemplate"].get<std::string>(), std::string("test://template/{id}/data"));

    std::set<std::string> prompts;
    for (const auto& p : state->prompts.list_prompts_json()) prompts.insert(p["name"].get<std::string>());
    const std::set<std::string> expected_prompts = {"test_simple_prompt", "test_prompt_with_arguments",
                                                    "test_prompt_with_embedded_resource", "test_prompt_with_image",
                                                    "test_input_required_result_prompt"};
    REQUIRE(prompts == expected_prompts);
}

TEST_CASE("conformance plugin: content tools return the suite's exact contents") {
    auto state = fixture_server();
    REQUIRE_EQ(first_text(result_of(*state, call("test_simple_text"))),
               std::string("This is a simple text response for testing."));

    json image = result_of(*state, call("test_image_content"))["content"][0];
    REQUIRE_EQ(image["type"].get<std::string>(), std::string("image"));
    REQUIRE_EQ(image["mimeType"].get<std::string>(), std::string("image/png"));
    REQUIRE_EQ(image["data"].get<std::string>(), std::string(kRedPixel));

    json audio = result_of(*state, call("test_audio_content"))["content"][0];
    REQUIRE_EQ(audio["type"].get<std::string>(), std::string("audio"));
    REQUIRE_EQ(audio["mimeType"].get<std::string>(), std::string("audio/wav"));
    REQUIRE(audio["data"].get<std::string>().rfind("UklGR", 0) == 0);  // "RIFF"

    json embedded = result_of(*state, call("test_embedded_resource"))["content"][0];
    REQUIRE_EQ(embedded["type"].get<std::string>(), std::string("resource"));
    const json expected_embedded = {{"uri", "test://embedded-resource"}, {"mimeType", "text/plain"},
                                    {"text", "This is an embedded resource content."}};
    REQUIRE(embedded["resource"] == expected_embedded);

    json mixed = result_of(*state, call("test_multiple_content_types"))["content"];
    REQUIRE_EQ(mixed.size(), std::size_t(3));
    REQUIRE_EQ(mixed[0]["text"].get<std::string>(), std::string("Multiple content types test:"));
    REQUIRE_EQ(mixed[1]["type"].get<std::string>(), std::string("image"));
    REQUIRE_EQ(mixed[2]["resource"]["uri"].get<std::string>(), std::string("test://mixed-content-resource"));
    REQUIRE_EQ(mixed[2]["resource"]["mimeType"].get<std::string>(), std::string("application/json"));
    REQUIRE_EQ(mixed[2]["resource"]["text"].get<std::string>(), std::string("{\"test\":\"data\",\"value\":123}"));

    json error = result_of(*state, call("test_error_handling"));
    REQUIRE(error.value("isError", false));
    REQUIRE_EQ(first_text(error), std::string("This tool intentionally returns an error for testing"));

    json logging = dispatch(*state, call("test_logging_tool"));
    REQUIRE_EQ(first_text(logging["result"]), std::string("Logging evaluated"));
}

TEST_CASE("conformance plugin: test_tool_with_progress reports 0, 50, 100 of 100") {
    auto state = fixture_server();
    REQUIRE(state->tools.find_tool("test_tool_with_progress")->streams_progress);
    std::vector<std::pair<double, double>> seen;
    ToolContext::ProgressCallback progress = [&](double p, double t, std::string) -> net::awaitable<void> {
        seen.emplace_back(p, t);
        co_return;
    };
    json r = dispatch(*state, call("test_tool_with_progress"), progress);
    REQUIRE(r.contains("result"));
    const std::vector<std::pair<double, double>> expected = {{0, 100}, {50, 100}, {100, 100}};
    REQUIRE(seen == expected);
}

// Runs `req` with a log callback that records each notifications/message
// ("level: data") instead of sending it.
json dispatch_logged(const McpServerState& state, const json& req, const std::string& session,
                     std::vector<std::string>& logs) {
    ToolContext::LogCallback log = [&logs](LogLevel level, json data, std::string) -> net::awaitable<void> {
        logs.push_back(log_level_name(level) + ": " + data.get<std::string>());
        co_return;
    };
    return asio_full_mcp::testing::dispatch(state, req, {.session_id = session, .log = std::move(log)});
}

TEST_CASE("conformance plugin: logging tools log only at the level the client asked for") {
    auto state = fixture_server();
    const std::string session = state->sessions.create_session("2025-11-25", json::object());

    // 2025-11-25: nothing before logging/setLevel, then the three info messages.
    std::vector<std::string> logs;
    json r = dispatch_logged(*state, call("test_tool_with_logging"), session, logs);
    REQUIRE_EQ(first_text(r["result"]), std::string("Tool with logging executed successfully"));
    REQUIRE(logs.empty());
    REQUIRE_EQ(dispatch(*state, rpc("logging/setLevel", {{"level", "debug"}}))["result"], json::object());
    json set = dispatch_logged(*state, rpc("logging/setLevel", {{"level", "debug"}}), session, logs);
    REQUIRE_EQ(set["result"], json::object());
    dispatch_logged(*state, call("test_tool_with_logging"), session, logs);
    const std::vector<std::string> expected = {"info: Tool execution started", "info: Tool processing data",
                                               "info: Tool execution completed"};
    REQUIRE(logs == expected);

    // 2026-07-28: test_logging_tool logs only with _meta logLevel.
    logs.clear();
    dispatch_logged(*state, modern_call("test_logging_tool"), "", logs);
    REQUIRE(logs.empty());
    json with_level = modern_call("test_logging_tool");
    with_level["params"]["_meta"]["io.modelcontextprotocol/logLevel"] = "info";
    json lr = dispatch_logged(*state, with_level, "", logs);
    REQUIRE_EQ(first_text(lr["result"]), std::string("Logging evaluated"));
    REQUIRE_EQ(logs.size(), std::size_t(1));
}

TEST_CASE("conformance plugin: json_schema_2020_12_tool keeps the 2020-12 keywords in tools/list") {
    auto state = fixture_server();
    json schema;
    for (const auto& t : state->tools.list_tools_json()) {
        if (t["name"] == "json_schema_2020_12_tool") schema = t["inputSchema"];
    }
    REQUIRE_EQ(schema["$schema"].get<std::string>(), std::string("https://json-schema.org/draft/2020-12/schema"));
    REQUIRE_EQ(schema["$defs"]["address"]["$anchor"].get<std::string>(), std::string("addressDef"));
    REQUIRE_EQ(schema["properties"]["address"]["$ref"].get<std::string>(), std::string("#/$defs/address"));
    REQUIRE(schema["allOf"][0]["anyOf"].is_array());
    REQUIRE(schema.contains("if") && schema.contains("then") && schema.contains("else"));
    REQUIRE(schema["additionalProperties"] == json(false));
    // The core's argument check accepts a call the schema allows.
    json r = dispatch(*state, call("json_schema_2020_12_tool", {{"name", "x"}, {"email", "a@example.invalid"}}));
    REQUIRE_FALSE(r["result"].value("isError", false));
}

TEST_CASE("conformance plugin: 2025-11-25 elicitation tools ask the suite's questions") {
    auto state = fixture_server();

    FakeUser user{.answer = {"accept", {{"username", "testuser"}, {"email", "test@example.com"}}}};
    json r = dispatch(*state, call("test_elicitation", {{"message", "Please provide your information"}}), nullptr,
                      user.callback());
    REQUIRE_EQ(user.asked, 1);
    REQUIRE_EQ(user.message, std::string("Please provide your information"));
    REQUIRE_EQ(user.schema["required"], json({"username", "email"}));
    REQUIRE_EQ(first_text(r["result"]),
               std::string("User response: action=accept, content={\"email\":\"test@example.com\",\"username\":\"testuser\"}"));

    FakeUser defaults{.answer = {"decline", json::object()}};
    r = dispatch(*state, call("test_elicitation_sep1034_defaults"), nullptr, defaults.callback());
    json props = defaults.schema["properties"];
    REQUIRE_EQ(props["name"]["default"].get<std::string>(), std::string("John Doe"));
    REQUIRE(props["age"]["default"] == json(30) && props["age"]["type"] == "integer");
    REQUIRE(props["score"]["default"] == json(95.5) && props["score"]["type"] == "number");
    REQUIRE_EQ(props["status"]["default"].get<std::string>(), std::string("active"));
    REQUIRE_EQ(props["status"]["enum"], json({"active", "inactive", "pending"}));
    REQUIRE(props["verified"]["default"] == json(true));
    REQUIRE_EQ(first_text(r["result"]), std::string("Elicitation completed: action=decline, content={}"));

    FakeUser enums{.answer = {"cancel", json::object()}};
    dispatch(*state, call("test_elicitation_sep1330_enums"), nullptr, enums.callback());
    props = enums.schema["properties"];
    REQUIRE(props["untitledSingle"]["enum"].is_array() && !props["untitledSingle"].contains("oneOf"));
    REQUIRE_EQ(props["titledSingle"]["oneOf"][0]["const"].get<std::string>(), std::string("value1"));
    REQUIRE_EQ(props["titledSingle"]["oneOf"][0]["title"].get<std::string>(), std::string("First Option"));
    REQUIRE_EQ(props["legacyEnum"]["enumNames"].size(), props["legacyEnum"]["enum"].size());
    REQUIRE(props["untitledMulti"]["type"] == "array" && props["untitledMulti"]["items"]["enum"].is_array());
    REQUIRE_EQ(props["titledMulti"]["items"]["anyOf"][2]["title"].get<std::string>(), std::string("Third Choice"));
}

TEST_CASE("conformance plugin: test_sampling asks the suite's sampling question (2025-11-25)") {
    auto state = fixture_server();
    json asked;
    ToolContext::ClientRequestCallback llm = [&](std::string method, json params) -> net::awaitable<InputResult> {
        REQUIRE_EQ(method, std::string(kSamplingMethod));
        asked = std::move(params);
        co_return InputResult{"accept", {{"role", "assistant"}, {"model", "test-model"},
                                         {"content", {{"type", "text"}, {"text", "This is a test response"}}}}};
    };
    const json req = call("test_sampling", {{"prompt", "Test prompt for sampling"}});
    // The session declared sampling at initialize (ToolContext::can_ask()).
    const std::string session = state->sessions.create_session("2025-11-25", json::object());
    state->sessions.record_initialize(session, "2025-11-25", json::object(), {{"sampling", json::object()}});
    json r = asio_full_mcp::testing::dispatch(*state, req, {.session_id = session, .client_request = llm});
    const json expected = {{"messages", {{{"role", "user"}, {"content", {{"type", "text"}, {"text", "Test prompt for sampling"}}}}}},
                           {"maxTokens", 100}};
    REQUIRE_EQ(asked, expected);
    REQUIRE_EQ(first_text(r["result"]), std::string("LLM response: This is a test response"));

    // A client without sampling: an error result, nothing asked.
    json no = dispatch(*state, call("test_sampling", {{"prompt", "x"}}));
    REQUIRE(no["result"]["isError"].get<bool>());
}

TEST_CASE("conformance plugin: 2026-07-28 input-required tools complete over MRTR retries") {
    auto state = fixture_server();

    json first = result_of(*state, modern_call("test_input_required_result_elicitation"));
    auto [key, request] = only_input_request(first);
    REQUIRE_EQ(request["method"].get<std::string>(), std::string("elicitation/create"));
    REQUIRE_EQ(request["params"]["message"].get<std::string>(), std::string("What is your name?"));
    json done = result_of(*state, modern_call("test_input_required_result_elicitation", retry(first, {{"name", "Alice"}}), kFormCaps, 2));
    REQUIRE_EQ(first_text(done), std::string("Hello, Alice!"));

    first = result_of(*state, modern_call("test_input_required_result_request_state"));
    done = result_of(*state, modern_call("test_input_required_result_request_state", retry(first, {{"ok", true}}), kFormCaps, 2));
    REQUIRE(first_text(done).find("state-ok") != std::string::npos);

    json round1 = result_of(*state, modern_call("test_input_required_result_multi_round"));
    json round2 = result_of(*state, modern_call("test_input_required_result_multi_round", retry(round1, {{"name", "Alice"}}), kFormCaps, 2));
    REQUIRE(round2["requestState"] != round1["requestState"]);
    REQUIRE_EQ(only_input_request(round2).second["params"]["message"].get<std::string>(),
               std::string("Step 2: What is your favorite color?"));
    done = result_of(*state, modern_call("test_input_required_result_multi_round", retry(round2, {{"color", "blue"}}), kFormCaps, 3));
    REQUIRE_EQ(first_text(done), std::string("Multi-round complete for Alice who likes blue"));

    first = result_of(*state, modern_call("test_input_required_result_tampered_state"));
    json tampered = retry(first, {{"ok", true}});
    tampered["requestState"] = tampered["requestState"].get<std::string>() + "-TAMPERED";
    json rejected = dispatch(*state, modern_call("test_input_required_result_tampered_state", tampered, kFormCaps, 2));
    REQUIRE(rejected.contains("error"));
    REQUIRE_EQ(rejected["error"]["code"].get<int>(), -32602);
    done = result_of(*state, modern_call("test_input_required_result_tampered_state", retry(first, {{"ok", true}}), kFormCaps, 3));
    REQUIRE_EQ(first_text(done), std::string("integrity-ok: state verified"));

    // Streamed call: the question comes back as an InputRequiredResult.
    first = result_of(*state, modern_call("test_streaming_elicitation"));
    only_input_request(first);
    done = result_of(*state, modern_call("test_streaming_elicitation", retry(first, {{"ok", true}}), kFormCaps, 2));
    REQUIRE_EQ(first_text(done), std::string("Streaming complete"));
}

TEST_CASE("conformance plugin: resources and the template return the suite's contents") {
    auto state = fixture_server();
    json text = result_of(*state, rpc("resources/read", {{"uri", "test://static-text"}}))["contents"][0];
    const json expected_text = {{"uri", "test://static-text"}, {"mimeType", "text/plain"},
                                {"text", "This is the content of the static text resource."}};
    REQUIRE(text == expected_text);

    json binary = result_of(*state, rpc("resources/read", {{"uri", "test://static-binary"}}))["contents"][0];
    REQUIRE_EQ(binary["mimeType"].get<std::string>(), std::string("image/png"));
    REQUIRE_EQ(binary["blob"].get<std::string>(), std::string(kRedPixel));
    REQUIRE_FALSE(binary.contains("text"));

    json templ = result_of(*state, rpc("resources/read", {{"uri", "test://template/123/data"}}))["contents"][0];
    REQUIRE_EQ(templ["uri"].get<std::string>(), std::string("test://template/123/data"));
    REQUIRE_EQ(templ["mimeType"].get<std::string>(), std::string("application/json"));
    const json expected_body = {{"id", "123"}, {"templateTest", true}, {"data", "Data for ID: 123"}};
    REQUIRE(json::parse(templ["text"].get<std::string>()) == expected_body);

    json watched = result_of(*state, rpc("resources/read", {{"uri", "test://watched-resource"}}))["contents"][0];
    REQUIRE_EQ(watched["uri"].get<std::string>(), std::string("test://watched-resource"));
}

TEST_CASE("conformance plugin: prompts return the suite's messages") {
    auto state = fixture_server();
    json simple = result_of(*state, rpc("prompts/get", {{"name", "test_simple_prompt"}}))["messages"];
    REQUIRE_EQ(simple.size(), std::size_t(1));
    REQUIRE_EQ(simple[0]["role"].get<std::string>(), std::string("user"));
    REQUIRE_EQ(simple[0]["content"]["text"].get<std::string>(), std::string("This is a simple prompt for testing."));

    json args = result_of(*state, rpc("prompts/get", {{"name", "test_prompt_with_arguments"},
                                                      {"arguments", {{"arg1", "hello"}, {"arg2", "world"}}}}))["messages"];
    REQUIRE_EQ(args[0]["content"]["text"].get<std::string>(), std::string("Prompt with arguments: arg1='hello', arg2='world'"));
    json missing = dispatch(*state, rpc("prompts/get", {{"name", "test_prompt_with_arguments"}, {"arguments", {{"arg1", "x"}}}}));
    REQUIRE_EQ(missing["error"]["code"].get<int>(), -32602);

    json embedded = result_of(*state, rpc("prompts/get", {{"name", "test_prompt_with_embedded_resource"},
                                                          {"arguments", {{"resourceUri", "test://example-resource"}}}}))["messages"];
    REQUIRE_EQ(embedded.size(), std::size_t(2));
    REQUIRE_EQ(embedded[0]["content"]["type"].get<std::string>(), std::string("resource"));
    REQUIRE_EQ(embedded[0]["content"]["resource"]["uri"].get<std::string>(), std::string("test://example-resource"));
    REQUIRE_EQ(embedded[0]["content"]["resource"]["text"].get<std::string>(), std::string("Embedded resource content for testing."));
    REQUIRE_EQ(embedded[1]["content"]["text"].get<std::string>(), std::string("Please process the embedded resource above."));

    json image = result_of(*state, rpc("prompts/get", {{"name", "test_prompt_with_image"}}))["messages"];
    REQUIRE_EQ(image[0]["content"]["type"].get<std::string>(), std::string("image"));
    REQUIRE_EQ(image[0]["content"]["data"].get<std::string>(), std::string(kRedPixel));
    REQUIRE_EQ(image[0]["content"]["mimeType"].get<std::string>(), std::string("image/png"));
    REQUIRE_EQ(image[1]["content"]["text"].get<std::string>(), std::string("Please analyze the image above."));
}

TEST_CASE("conformance plugin: test_missing_capability needs sampling (-32021 with requiredCapabilities)") {
    auto state = fixture_server();
    json res = dispatch(*state, modern_call("test_missing_capability", json::object(), json::object(), 401));
    REQUIRE_EQ(res["id"].get<int>(), 401);
    REQUIRE_EQ(res["error"]["code"].get<int>(), -32021);
    const json sampling = {{"sampling", json::object()}};
    REQUIRE_EQ(res["error"]["data"]["requiredCapabilities"], sampling);
    json ok = result_of(*state, modern_call("test_missing_capability", json::object(), sampling));
    REQUIRE_EQ(first_text(ok), std::string("Success"));
}

TEST_CASE("conformance plugin: sampling, roots, several inputs per round, capability filter, prompt (2026-07-28)") {
    auto state = fixture_server();
    const json all_caps = {{"elicitation", json::object()}, {"sampling", json::object()},
                           {"roots", {{"listChanged", true}}}};
    const json sampled = {{"role", "assistant"}, {"content", {{"type", "text"}, {"text", "Paris"}}},
                          {"model", "test-model"}, {"stopReason", "endTurn"}};
    const json roots = {{"roots", json::array({{{"uri", "file:///test/root"}, {"name", "Test Root"}}})}};
    auto answer_with = [](const json& asked, json responses) {
        json a = asked;
        return json{{"inputResponses", std::move(responses)}, {"requestState", a["requestState"]}};
    };

    // Sampling under the suite's key.
    json first = result_of(*state, modern_call("test_input_required_result_sampling", json::object(), all_caps));
    auto [skey, sreq] = only_input_request(first);
    REQUIRE_EQ(skey, std::string("capital_question"));
    REQUIRE_EQ(sreq["method"].get<std::string>(), std::string("sampling/createMessage"));
    REQUIRE_EQ(sreq["params"]["maxTokens"].get<int>(), 100);
    json done = result_of(*state, modern_call("test_input_required_result_sampling",
                                              answer_with(first, {{"capital_question", sampled}}), all_caps, 2));
    REQUIRE_EQ(first_text(done), std::string("Sampling result: Paris"));

    // roots/list.
    first = result_of(*state, modern_call("test_input_required_result_list_roots", json::object(), all_caps));
    auto [rkey, rreq] = only_input_request(first);
    REQUIRE_EQ(rkey, std::string("client_roots"));
    REQUIRE_EQ(rreq["method"].get<std::string>(), std::string("roots/list"));
    done = result_of(*state, modern_call("test_input_required_result_list_roots",
                                         answer_with(first, {{"client_roots", roots}}), all_caps, 2));
    REQUIRE_EQ(first_text(done), std::string("Client roots: file:///test/root"));

    // Three requests of three kinds in one round.
    first = result_of(*state, modern_call("test_input_required_result_multiple_inputs", json::object(), all_caps));
    json fr = first;
    REQUIRE_EQ(fr["inputRequests"].size(), std::size_t(3));
    REQUIRE_EQ(fr["inputRequests"]["user_name"]["method"].get<std::string>(), std::string("elicitation/create"));
    REQUIRE_EQ(fr["inputRequests"]["greeting"]["method"].get<std::string>(), std::string("sampling/createMessage"));
    REQUIRE_EQ(fr["inputRequests"]["client_roots"]["method"].get<std::string>(), std::string("roots/list"));
    const json name = {{"action", "accept"}, {"content", {{"name", "Alice"}}}};
    done = result_of(*state, modern_call("test_input_required_result_multiple_inputs",
                                         answer_with(first, {{"user_name", name}, {"greeting", sampled},
                                                             {"client_roots", roots}}), all_caps, 2));
    REQUIRE_EQ(first_text(done), std::string("Name: Alice, greeting: Paris, roots: file:///test/root"));

    // Capability filter: a client with sampling only is never sent elicitation/create.
    first = result_of(*state, modern_call("test_input_required_result_capabilities", json::object(),
                                          {{"sampling", json::object()}}));
    REQUIRE_EQ(only_input_request(first).first, std::string("capital_question"));
    json none = result_of(*state, modern_call("test_input_required_result_capabilities", json::object(), json::object()));
    REQUIRE_EQ(first_text(none), std::string("The client can't be asked anything."));

    // The suite answers "user_name" up front (no requestState) plus unknown keys.
    done = result_of(*state, modern_call("test_input_required_result_elicitation",
                                         {{"inputResponses", {{"user_name", name},
                                                              {"unknown_extra_key", {{"action", "accept"}}}}}}));
    REQUIRE_EQ(first_text(done), std::string("Hello, Alice!"));
    // A value that is not an object: -32602.
    json bad = dispatch(*state, modern_call("test_input_required_result_elicitation",
                                            {{"inputResponses", {{"user_name", 12345}}}}));
    REQUIRE_EQ(bad["error"]["code"].get<int>(), -32602);

    // MRTR on prompts/get.
    json get = rpc("prompts/get", {{"name", "test_input_required_result_prompt"},
                                   {"_meta", {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                                              {"io.modelcontextprotocol/clientCapabilities", kFormCaps}}}});
    first = result_of(*state, get);
    auto [pkey, preq] = only_input_request(first);
    REQUIRE_EQ(pkey, std::string("user_context"));
    json again = get;
    again["id"] = 2;
    again["params"].update(answer_with(first, {{"user_context", {{"action", "accept"}, {"content", {{"context", "testing"}}}}}}));
    json prompt = result_of(*state, again);
    REQUIRE_EQ(prompt["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(prompt["messages"][0]["content"]["text"].get<std::string>(), std::string("Answer using this context: testing"));
    // 2025-11-25: a prompt can't ask; it gets "unsupported" and completes.
    json legacy = result_of(*state, rpc("prompts/get", {{"name", "test_input_required_result_prompt"}}));
    REQUIRE_EQ(legacy["messages"][0]["content"]["text"].get<std::string>(), std::string("Answer using this context: none"));
}

TEST_CASE("conformance plugin: trigger tools notify subscribed list-change streams only") {
    auto state = fixture_server();
    net::io_context ioc;
    NotificationFilter tools_only;
    tools_only.tools_list_changed = true;
    auto [tools_id, tools_channel] = state->notifications.subscribe(ioc.get_executor(), tools_only);
    NotificationFilter prompts_only;
    prompts_only.prompts_list_changed = true;
    auto [prompts_id, prompts_channel] = state->notifications.subscribe(ioc.get_executor(), prompts_only);

    REQUIRE_EQ(first_text(result_of(*state, call("test_trigger_tool_change"))), std::string("Mutation triggered"));
    REQUIRE_EQ(first_text(result_of(*state, call("test_trigger_prompt_change", json::object(), 2))),
               std::string("Mutation triggered"));
    std::vector<std::string> got_tools, got_prompts;
    auto drain = [](auto& channel, std::vector<std::string>& out) {
        channel->try_receive([&](boost::system::error_code ec, json note) {
            if (!ec) out.push_back(note["method"].get<std::string>());
        });
    };
    drain(tools_channel, got_tools);
    drain(tools_channel, got_tools);
    drain(prompts_channel, got_prompts);
    drain(prompts_channel, got_prompts);
    REQUIRE(got_tools == std::vector<std::string>{"notifications/tools/list_changed"});
    REQUIRE(got_prompts == std::vector<std::string>{"notifications/prompts/list_changed"});
    // The lists themselves are unchanged (the hooks only notify).
    REQUIRE(state->tools.find_tool("test_simple_text") != nullptr);
    state->notifications.unsubscribe(tools_id);
    state->notifications.unsubscribe(prompts_id);
}

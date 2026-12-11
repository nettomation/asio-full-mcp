// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "protocol_version.hpp"
#include "dispatcher.hpp"
#include "schema_validation.hpp"
#include "request_context_parse.hpp"
#include "asio_full_mcp/client_requests.hpp"
#include "input_required.hpp"
#include "subscriptions.hpp"

json make_rpc_error(const json& id, int code, const std::string& message) {
    return {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", {{"code", code}, {"message", message}}}
    };
}

json missing_required_client_capability_error(const json& id, const json& missing) {
    std::string names;
    if (missing.is_object()) {
        for (const auto& [name, value] : missing.items()) names += (names.empty() ? "" : ", ") + name;
    }
    return {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", {
            {"code", kMissingRequiredClientCapabilityCode},
            {"message", "Server requires the " + names + " capability for this request"},
            {"data", {{"requiredCapabilities", missing}}}
        }}
    };
}

std::string json_string_or(const json& obj, const char* key, std::string fallback) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    return (it != obj.end() && it->is_string()) ? it->get<std::string>() : fallback;
}

static net::awaitable<json> dispatch_mcp_request_impl(
    const json& req,
    const McpServerState& state,
    ToolContext::ProgressCallback progress_cb,
    std::string session_id,
    std::string bearer_token,
    ToolContext::ElicitCallback elicit_cb,
    ToolContext::LogCallback log_cb,
    ToolContext::ClientRequestCallback client_request_cb,
    RequestContext request
);

// Methods whose 2026-07-28 result is a CacheableResult (schema: DiscoverResult,
// ListToolsResult, ListResourcesResult, ListResourceTemplatesResult,
// ReadResourceResult, ListPromptsResult): "ttlMs" and "cacheScope" are
// required there.
static bool has_cacheable_result(const std::string& method) {
    return method == "server/discover" || method == "tools/list" || method == "resources/list" ||
           method == "resources/templates/list" || method == "resources/read" || method == "prompts/list";
}

// Result fields 2026-07-28 adds to every result: "resultType" ("Servers
// implementing this protocol version MUST include this field"; "complete"
// until MRTR's "input_required" exists) and
// _meta["io.modelcontextprotocol/serverInfo"] ("Servers SHOULD include this
// field on every response"). Cacheable results get ttlMs 0 ("SHOULD be
// considered immediately stale": tools and resources can change at any time)
// and cacheScope "private" (lists may depend on who is signed in). Fields a
// handler already set are kept. Errors are left as they are.
static void add_modern_result_fields(json& response, const std::string& method, const McpServerState& state) {
    auto result = response.find("result");
    if (result == response.end() || !result->is_object()) return;
    if (!result->contains("resultType")) (*result)["resultType"] = "complete";
    json& meta = (*result)["_meta"];
    if (!meta.is_object()) meta = json::object();
    meta[mcp_meta::kServerInfo] = state.server_info;
    if (has_cacheable_result(method)) {
        if (!result->contains("ttlMs")) (*result)["ttlMs"] = 0;
        if (!result->contains("cacheScope")) (*result)["cacheScope"] = "private";
    }
}

net::awaitable<json> dispatch_mcp_request(
    const json& req,
    const McpServerState& state,
    ToolContext::ProgressCallback progress_cb,
    std::string session_id,
    std::string bearer_token,
    ToolContext::ElicitCallback elicit_cb,
    ToolContext::LogCallback log_cb,
    ToolContext::ClientRequestCallback client_request_cb
) {
    // id is echoed back in errors; only take it if it's a legal JSON-RPC id.
    json id = nullptr;
    if (req.is_object()) {
        auto it = req.find("id");
        if (it != req.end() && (it->is_string() || it->is_number())) id = *it;
    }
    try {
        auto checked = check_mcp_request(req, state, session_id);
        if (auto* error = std::get_if<json>(&checked)) co_return std::move(*error);
        RequestContext request = std::get<RequestContext>(std::move(checked));
        const bool modern = request.modern;
        // 2026-07-28 has no server-initiated requests ("The server MUST NOT
        // write JSON-RPC requests to stdout", basic/transports/stdio); asking
        // the client is an InputRequiredResult instead (MRTR, tools/call and
        // prompts/get below, input_required.hpp). Session capabilities don't apply either
        // ("Servers MUST NOT infer capabilities from prior requests").
        if (modern) {
            elicit_cb = nullptr;
            client_request_cb = nullptr;
        }
        const std::string method = json_string_or(req, "method");
        json response = co_await dispatch_mcp_request_impl(req, state, std::move(progress_cb), std::move(session_id),
                                                           std::move(bearer_token), std::move(elicit_cb),
                                                           std::move(log_cb), std::move(client_request_cb),
                                                           std::move(request));
        if (modern || method == "server/discover") add_modern_result_fields(response, method, state);
        co_return response;
    } catch (const MissingRequiredClientCapability& e) {
        // Thrown by a handler that needs a capability only in some cases.
        co_return missing_required_client_capability_error(id, e.required());
    } catch (const json::exception& e) {
        // Wrong JSON types in params/arguments (e.g. "name": 5).
        co_return make_rpc_error(id, -32602, std::string("Invalid params: ") + e.what());
    } catch (const std::exception& e) {
        std::cerr << "Unhandled exception in MCP request: " << e.what() << "\n";
        co_return make_rpc_error(id, -32603, "Internal error");
    }
}

std::variant<RequestContext, json> check_mcp_request(const json& req, const McpServerState& state,
                                                     const std::string& session_id) {
    json id = nullptr;  // echoed in errors only if it is a legal JSON-RPC id
    if (req.is_object()) {
        auto it = req.find("id");
        if (it != req.end() && (it->is_string() || it->is_number())) id = *it;
    }
    auto parsed = parse_request_context(req, state.sessions, session_id);
    if (auto error = request_context_error(id, parsed)) return std::move(*error);
    RequestContext request = std::get<RequestContext>(std::move(parsed));

    // Spec basic, "Per-request protocol fields": "If processing a request
    // requires a capability the client did not include in
    // io.modelcontextprotocol/clientCapabilities, the server MUST return a
    // MissingRequiredClientCapabilityError (-32021)". Older revisions check
    // the capabilities from `initialize` the same way.
    if (json_string_or(req, "method") == "tools/call") {
        auto params = req.find("params");
        if (params != req.end() && params->is_object()) {
            if (const ToolDefinition* tool = state.tools.find_tool(json_string_or(*params, "name"))) {
                json missing = missing_client_capabilities(tool->required_client_capabilities,
                                                           request.client_capabilities);
                if (!missing.empty()) return missing_required_client_capability_error(id, missing);
            }
        }
    }
    return request;
}

// 2026-07-28: questions to the client become a multi round-trip request
// (spec basic/patterns/mrtr) for tools/call and prompts/get. Starts the
// round of a request: a retry's requestState is checked here, before the
// handler runs (the error message on failure). Each question is offered only
// when this request's capabilities declare its method (input_required.hpp).
static std::variant<std::shared_ptr<mcp_mrtr::Round>, std::string> start_mrtr_round(
    const std::string& method, const std::string& name, const json& args, const json& params,
    const RequestContext& request, const std::string& bearer_token, long long now) {
    auto round = std::make_shared<mcp_mrtr::Round>();
    round->principal = mcp_mrtr::principal_of(bearer_token, now);
    round->method = method;
    round->name = name;
    round->args_digest = mcp_oauth::sha256_base64url(args.dump());
    round->client_capabilities = request.client_capabilities;
    if (std::string err = mcp_mrtr::load_retry(*round, params, now); !err.empty()) return err;
    return round;
}

// Capabilities of `initialize` and server/discover. `completions` only while a
// plugin offers some (spec server/utilities/completion: "Servers that support
// completions MUST declare the completions capability"); without it
// completion/complete stays an unknown method (-32601).
static bool offers_completions(const McpServerState& state) {
    return state.prompts.has_completions() || state.resources.has_completions();
}

static json server_capabilities(const McpServerState& state, json resources) {
    json caps = {
        {"tools", {{"listChanged", true}}},
        {"resources", std::move(resources)},
        {"prompts", {{"listChanged", true}}},
        {"logging", json::object()}
    };
    if (offers_completions(state)) caps["completions"] = json::object();
    return caps;
}

// True if `name` is one of the {variables} of a URI template.
static bool template_has_variable(const std::string& uri_template, const std::string& name) {
    for (std::size_t open = uri_template.find('{'); open != std::string::npos;
         open = uri_template.find('{', open + 1)) {
        std::size_t close = uri_template.find('}', open + 1);
        if (close == std::string::npos) break;
        if (uri_template.compare(open + 1, close - open - 1, name) == 0) return true;
    }
    return false;
}

// completion/complete (spec server/utilities/completion), same in both
// revisions. Finds the handler of the referenced prompt argument or template
// variable; an unknown prompt, template or argument is Invalid params
// (-32602). An argument without a handler gets no suggestions. At most
// kMaxCompletionValues values are sent; total/hasMore tell the rest.
static net::awaitable<json> complete_argument(json id, const json& req, const McpServerState& state,
                                              std::string session_id, std::string bearer_token,
                                              RequestContext request) {
    auto params = req.find("params");
    if (params == req.end() || !params->is_object()) {
        co_return make_rpc_error(id, -32602, "Invalid params: expected object");
    }
    auto ref = params->find("ref");
    auto argument = params->find("argument");
    if (ref == params->end() || !ref->is_object() || argument == params->end() || !argument->is_object()) {
        co_return make_rpc_error(id, -32602, "Invalid params: ref and argument objects are required");
    }
    auto arg_name = argument->find("name");
    auto arg_value = argument->find("value");
    if (arg_name == argument->end() || !arg_name->is_string() || arg_value == argument->end() ||
        !arg_value->is_string()) {
        co_return make_rpc_error(id, -32602, "Invalid params: argument.name and argument.value must be strings");
    }
    const std::string name = arg_name->get<std::string>();
    const std::string value = arg_value->get<std::string>();

    // Arguments the user already filled in (context.arguments).
    CompletionArguments context;
    if (auto ctx_it = params->find("context"); ctx_it != params->end() && ctx_it->is_object()) {
        if (auto args = ctx_it->find("arguments"); args != ctx_it->end() && args->is_object()) {
            for (const auto& [key, val] : args->items()) {
                if (val.is_string()) context[key] = val.get<std::string>();
            }
        }
    }

    const CompletionHandler* handler = nullptr;
    const std::string type = json_string_or(*ref, "type");
    if (type == "ref/prompt") {
        const std::string prompt_name = json_string_or(*ref, "name");
        const PromptDefinition* prompt = state.prompts.find_prompt(prompt_name);
        if (!prompt) co_return make_rpc_error(id, -32602, "Unknown prompt: " + prompt_name);
        auto spec = std::find_if(prompt->arguments.begin(), prompt->arguments.end(),
                                 [&](const PromptArgument& a) { return a.name == name; });
        if (spec == prompt->arguments.end()) {
            co_return make_rpc_error(id, -32602, "Unknown argument of prompt " + prompt_name + ": " + name);
        }
        handler = &spec->completion;
    } else if (type == "ref/resource") {
        const std::string uri = json_string_or(*ref, "uri");
        const ResourceTemplateDefinition* tmpl = state.resources.find_template(uri);
        if (!tmpl) co_return make_rpc_error(id, -32602, "Unknown resource template: " + uri);
        if (!template_has_variable(tmpl->uri_template, name)) {
            co_return make_rpc_error(id, -32602, "Unknown variable of resource template " + uri + ": " + name);
        }
        if (auto it = tmpl->completions.find(name); it != tmpl->completions.end()) handler = &it->second;
    } else {
        co_return make_rpc_error(id, -32602, "Invalid params: ref.type must be ref/prompt or ref/resource");
    }

    std::vector<std::string> values;
    if (handler && *handler) {
        ToolContext ctx(id, state.shutdown, nullptr, std::move(session_id), std::move(bearer_token), nullptr,
                        std::move(request));
        values = co_await (*handler)(value, context, ctx);
    }
    const std::size_t total = values.size();
    if (values.size() > kMaxCompletionValues) values.resize(kMaxCompletionValues);
    co_return json{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"result", {{"completion", {{"values", std::move(values)}, {"total", total},
                                    {"hasMore", total > kMaxCompletionValues}}}}}
    };
}

static net::awaitable<json> dispatch_mcp_request_impl(
    const json& req,
    const McpServerState& state,
    ToolContext::ProgressCallback progress_cb,
    std::string session_id,
    std::string bearer_token,
    ToolContext::ElicitCallback elicit_cb,
    ToolContext::LogCallback log_cb,
    ToolContext::ClientRequestCallback client_request_cb,
    RequestContext request
) {
    std::string method = json_string_or(req, "method");
    json id = req.value("id", json(nullptr));

    // Removed in 2026-07-28 (changelog: no initialize handshake, no ping, log
    // level per request in _meta). Spec basic/transports, Streamable HTTP:
    // a server that does not implement a method "MUST respond with 404 Not
    // Found and a JSON-RPC error with code -32601" (the HTTP status is set by
    // the transport). Legacy requests keep them.
    if (request.modern && (method == "initialize" || method == "ping" || method == "logging/setLevel")) {
        co_return make_rpc_error(id, -32601, "Method not found: " + method);
    }

    if (method == "initialize") {
        std::string requested;
        json capabilities = json::object();
        json client_info = json::object();
        if (req.contains("params") && req["params"].is_object()) {
            requested = json_string_or(req["params"], "protocolVersion");
            capabilities = req["params"].value("capabilities", json::object());
            client_info = req["params"].value("clientInfo", json::object());
        }
        const std::string negotiated = negotiate_protocol_version(requested);
        // The one place a session learns its revision and what its client
        // supports (e.g. elicitation, see session_can_elicit()), for every
        // transport; later requests read it back as their RequestContext.
        state.sessions.record_initialize(session_id, negotiated, std::move(client_info), std::move(capabilities));
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {
                {"protocolVersion", negotiated},
                {"capabilities", server_capabilities(state, {{"listChanged", true}, {"subscribe", true}})},
                {"serverInfo", state.server_info}
            }}
        };
    }

    // Spec 2026-07-28 server/discover: "Servers MUST implement it". Answered
    // for requests of either era (a dual-era stdio client probes with it).
    // add_modern_result_fields() adds resultType, serverInfo, ttlMs and
    // cacheScope. listChanged / subscribe: 2026-07-28 delivers list changes
    // and resource updates on subscriptions/listen streams (transports,
    // subscriptions.hpp); clients opt in per type there.
    if (method == "server/discover") {
        json versions = json::array();
        for (auto v : kAdvertisedProtocolVersions) versions.push_back(std::string(v));
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {
                {"supportedVersions", std::move(versions)},
                {"capabilities", server_capabilities(state, {{"listChanged", true}, {"subscribe", true}})}
            }}
        };
    }

    if (method == "ping") {
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", json::object()}
        };
    }

    // Spec 2025-11-25 server/utilities/logging: the minimum level of the
    // notifications/message this session's tool calls send from now on
    // (ToolContext::log()). Until a client sends it, it gets no log messages
    // (the spec leaves the default to the server). Answer: empty result.
    if (method == "logging/setLevel") {
        const json* params = req.contains("params") && req["params"].is_object() ? &req["params"] : nullptr;
        std::optional<LogLevel> level = params ? parse_log_level(json_string_or(*params, "level")) : std::nullopt;
        if (!level) {
            co_return make_rpc_error(id, -32602, "Invalid params: level must be one of debug, info, notice, "
                                                 "warning, error, critical, alert, emergency");
        }
        // No session (session tracking off): accepted, but nothing to keep
        // the level in, so no log messages follow.
        state.sessions.set_log_level(session_id, *level);
        co_return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", json::object()}};
    }

    if (method == "tools/list") {
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {{"tools", state.tools.list_tools_json()}}}
        };
    }

    if (method == "tools/call") {
        if (!req.contains("params") || !req["params"].is_object()) {
            co_return make_rpc_error(id, -32602, "Invalid params: expected object");
        }

        std::string tool_name = json_string_or(req["params"], "name");
        const ToolDefinition* tool = state.tools.find_tool(tool_name);
        if (!tool) {
            co_return make_rpc_error(id, -32602, "Unknown tool: " + tool_name);
        }

        json args = json::object();
        if (req["params"].contains("arguments")) {
            if (!req["params"]["arguments"].is_object()) {
                co_return make_rpc_error(id, -32602, "Invalid arguments: expected object");
            }
            args = req["params"]["arguments"];
        }

        // Arguments are checked against the tool's inputSchema here, for every
        // plugin, so handlers never see missing or mistyped arguments. The
        // error is a tool result (isError) so the model can read and fix it.
        if (std::string err = validate_tool_arguments(args, tool->input_schema); !err.empty()) {
            state.stats.record_tool_call(tool_name, true);
            co_return json{{"jsonrpc", "2.0"}, {"id", id},
                           {"result", ToolRegistry::make_text_result("Invalid arguments: " + err, true)}};
        }

        // 2026-07-28: questions become a multi round-trip request.
        std::shared_ptr<mcp_mrtr::Round> round;
        ToolContext::InputCallback input_cb;
        const long long now = mcp_oauth::now_seconds();
        if (request.modern) {
            auto started = start_mrtr_round(method, tool_name, args, req["params"], request, bearer_token, now);
            if (auto* err = std::get_if<std::string>(&started)) co_return make_rpc_error(id, -32602, *err);
            round = std::get<std::shared_ptr<mcp_mrtr::Round>>(std::move(started));
            input_cb = mcp_mrtr::make_mrtr_input_callback(round);
        }

        ToolContext ctx(id, state.shutdown, std::move(progress_cb), session_id, bearer_token,
                        std::move(elicit_cb), std::move(request), std::move(log_cb), std::move(input_cb),
                        std::move(client_request_cb));
        json result = co_await state.tools.call_tool(*tool, std::move(args), ctx);
        if (round && !round->pending.empty()) {
            // The tool returned without acting (questions still open): its
            // result is replaced by the questions.
            if (auto asking = mcp_mrtr::input_required_result(*round, now)) {
                co_return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(*asking)}};
            }
            result = ToolRegistry::make_text_result("The tool asked more questions than allowed in one call.", true);
        }
        state.stats.record_tool_call(tool_name, result.is_object() && result.value("isError", false));
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", std::move(result)}
        };
    }

    if (method == "resources/list") {
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {{"resources", state.resources.list_resources_json()}}}
        };
    }

    if (method == "resources/templates/list") {
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {{"resourceTemplates", state.resources.list_templates_json()}}}
        };
    }

    if (method == "resources/read") {
        if (!req.contains("params") || !req["params"].is_object()) {
            co_return make_rpc_error(id, -32602, "Invalid params: expected object");
        }

        std::string uri = json_string_or(req["params"], "uri");
        if (uri.empty()) {
            co_return make_rpc_error(id, -32602, "Missing required parameter: uri");
        }

        auto content = co_await state.resources.read(uri);
        if (!content) {
            // Code per revision: 2025-11-25 (server/resources, "Error
            // Handling") lists -32002; 2026-07-28 requires -32602 (Invalid
            // Params, SEP-2164). Both carry the URI in data.uri.
            json error = make_rpc_error(id, request.modern ? -32602 : -32002, "Resource not found: " + uri);
            error["error"]["data"] = {{"uri", uri}};
            co_return error;
        }

        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {{"contents", json::array({content->to_json()})}}}
        };
    }

    // Spec 2025-11-25 server/resources, "Subscriptions": the session's stream
    // (HTTP GET stream, the stdio/WebSocket connection) gets
    // notifications/resources/updated for each URI it subscribed to (exact
    // match), until it unsubscribes or the session ends. The URIs live in the
    // session (SessionManager); the stream's hub filter asks it at publish
    // time. Any URI may be subscribed (a resource may appear later), at most
    // kMaxResourceSubscriptions per session. 2026-07-28 replaces both
    // methods with subscriptions/listen: Method not found there (below).
    if (!request.modern && (method == "resources/subscribe" || method == "resources/unsubscribe")) {
        const json* params = req.contains("params") && req["params"].is_object() ? &req["params"] : nullptr;
        const std::string uri = params ? json_string_or(*params, "uri") : "";
        if (uri.empty() || uri.size() > mcp_subscriptions::kMaxUriLength) {
            co_return make_rpc_error(id, -32602, "Invalid params: uri must be a non-empty URI string");
        }
        if (method == "resources/unsubscribe") {
            state.sessions.unsubscribe_resource(session_id, uri);
            co_return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", json::object()}};
        }
        switch (state.sessions.subscribe_resource(session_id, uri, mcp_subscriptions::kMaxResourceSubscriptions)) {
        case ResourceSubscribeResult::subscribed:
            co_return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", json::object()}};
        case ResourceSubscribeResult::too_many:
            co_return make_rpc_error(id, -32602, "Invalid params: at most " +
                                                     std::to_string(mcp_subscriptions::kMaxResourceSubscriptions) +
                                                     " resource subscriptions per session");
        case ResourceSubscribeResult::no_session:
            break;
        }
        co_return make_rpc_error(id, -32600, "Invalid Request: resources/subscribe needs an MCP session");
    }

    if (method == "completion/complete" && offers_completions(state)) {
        co_return co_await complete_argument(id, req, state, std::move(session_id), std::move(bearer_token),
                                             std::move(request));
    }

    if (method == "prompts/list") {
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {{"prompts", state.prompts.list_prompts_json()}}}
        };
    }

    if (method == "prompts/get") {
        if (!req.contains("params") || !req["params"].is_object()) {
            co_return make_rpc_error(id, -32602, "Invalid params: expected object");
        }

        std::string prompt_name = json_string_or(req["params"], "name");
        const PromptDefinition* prompt = state.prompts.find_prompt(prompt_name);
        if (!prompt) {
            co_return make_rpc_error(id, -32602, "Unknown prompt: " + prompt_name);
        }

        PromptArgumentsMap parsed_args;
        if (req["params"].contains("arguments")) {
            if (!req["params"]["arguments"].is_object()) {
                co_return make_rpc_error(id, -32602, "Invalid arguments: expected object");
            }
            for (const auto& [key, val] : req["params"]["arguments"].items()) {
                if (val.is_string()) {
                    parsed_args[key] = val.get<std::string>();
                } else if (!val.is_null()) {
                    parsed_args[key] = val.dump();
                }
            }
        }

        for (const auto& arg_spec : prompt->arguments) {
            if (arg_spec.required) {
                auto it = parsed_args.find(arg_spec.name);
                if (it == parsed_args.end() || it->second.empty()) {
                    co_return make_rpc_error(
                        id,
                        -32602,
                        "Missing required prompt argument: " + arg_spec.name
                    );
                }
            }
        }

        // 2026-07-28: questions become a multi round-trip request, as for
        // tools/call. 2025-11-25: prompts can't ask (no elicitation/create
        // outside tools/call), so ctx answers "unsupported".
        std::shared_ptr<mcp_mrtr::Round> round;
        ToolContext::InputCallback input_cb;
        const long long now = mcp_oauth::now_seconds();
        if (request.modern) {
            const json args = req["params"].value("arguments", json::object());
            auto started = start_mrtr_round(method, prompt_name, args, req["params"], request, bearer_token, now);
            if (auto* err = std::get_if<std::string>(&started)) co_return make_rpc_error(id, -32602, *err);
            round = std::get<std::shared_ptr<mcp_mrtr::Round>>(std::move(started));
            input_cb = mcp_mrtr::make_mrtr_input_callback(round);
        }
        ToolContext ctx(id, state.shutdown, nullptr, session_id, bearer_token, nullptr, std::move(request), nullptr,
                        std::move(input_cb));
        PromptResult result = co_await prompt->handler(parsed_args, ctx);
        if (round && !round->pending.empty()) {
            if (auto asking = mcp_mrtr::input_required_result(*round, now)) {
                co_return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(*asking)}};
            }
            co_return make_rpc_error(id, -32603, "The prompt asked more questions than allowed in one request.");
        }
        co_return json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", result.to_json()}
        };
    }

    co_return make_rpc_error(id, -32601, "Method not found: " + method);
}

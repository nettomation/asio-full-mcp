// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "dispatcher.hpp"

// completion/complete and the resource-not-found error
// in both revisions:
//   - plugins supply suggestions per prompt argument
//     (PromptArgument::completion) or template variable
//     (ResourceTemplateDefinition::completions); the `completions`
//     capability is advertised only while one exists;
//   - unknown prompt / template / argument -> -32602; at most 100 values,
//     total and hasMore tell the rest;
//   - resources/read of an unknown URI: -32002 (2025-11-25) or -32602
//     (2026-07-28), both with data.uri.

namespace {

const std::string kModern = "2026-07-28";

json run_dispatch(const json& req, const McpServerState& state) {
    net::io_context ioc;
    json out;
    net::co_spawn(ioc, dispatch_mcp_request(req, state),
                  [&](std::exception_ptr e, json r) { if (e) std::rethrow_exception(e); out = std::move(r); });
    ioc.run();
    return out;
}

json modern_meta() {
    return {{"io.modelcontextprotocol/protocolVersion", kModern},
            {"io.modelcontextprotocol/clientInfo", {{"name", "probe"}, {"version", "1"}}},
            {"io.modelcontextprotocol/clientCapabilities", json::object()}};
}

json rpc(const std::string& method, json params, bool modern = false) {
    if (modern) params["_meta"] = modern_meta();
    return {{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", std::move(params)}};
}

json complete_request(json ref, const std::string& arg, const std::string& value, bool modern = false,
                      json context = nullptr) {
    json params = {{"ref", std::move(ref)}, {"argument", {{"name", arg}, {"value", value}}}};
    if (!context.is_null()) params["context"] = {{"arguments", std::move(context)}};
    return rpc("completion/complete", std::move(params), modern);
}

json prompt_ref(const std::string& name) { return {{"type", "ref/prompt"}, {"name", name}}; }
json template_ref(const std::string& uri) { return {{"type", "ref/resource"}, {"uri", uri}}; }

void add_completing_plugin(McpServerState& state) {
    state.prompts.register_prompt({
        .name = "brew",
        .description = "desc",
        .arguments = {{.name = "style", .description = "beer style", .required = true,
                       .completion = complete_from({"Pilsner", "Porter", "Stout", "Pale Ale"})},
                      {.name = "notes", .description = "free text"},
                      // Echoes the context and the caller's revision back.
                      {.name = "echo", .description = "test",
                       .completion = [](const std::string& value, const CompletionArguments& context,
                                        const ToolContext& ctx) -> net::awaitable<std::vector<std::string>> {
                           std::vector<std::string> out{value, ctx.request().protocol_version};
                           auto it = context.find("style");
                           if (it != context.end()) out.push_back(it->second);
                           co_return out;
                       }}},
        .handler = [](const PromptArgumentsMap&, const ToolContext&) -> net::awaitable<PromptResult> {
            co_return PromptResult{};
        }
    });
    state.resources.register_template({
        .uri_template = "brew://batch/{batch}/step/{step}",
        .name = "Batch step",
        .description = "desc",
        .reader = [](const std::string& uri, const ResourceVariables&)
                      -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "text/plain", "x");
        },
        .completions = {{"batch", [](const std::string&, const CompletionArguments&, const ToolContext&)
                                      -> net::awaitable<std::vector<std::string>> {
            std::vector<std::string> many;
            for (int i = 0; i < 150; ++i) many.push_back("batch-" + std::to_string(i));
            co_return many;
        }}}
    });
}

json completion_of(const json& res) {
    json r = res;
    REQUIRE(r.contains("result"));
    return r["result"]["completion"];
}

int error_code(const json& res) {
    json r = res;
    REQUIRE(r.contains("error"));
    return r["error"]["code"].get<int>();
}

}  // namespace

TEST_CASE("completion: capability advertised only while a plugin offers completions") {
    McpServerState state;
    const json init = rpc("initialize", {{"protocolVersion", "2025-11-25"}});
    const json discover = rpc("server/discover", json::object(), true);
    json before_init = run_dispatch(init, state)["result"]["capabilities"];
    json before_discover = run_dispatch(discover, state)["result"]["capabilities"];
    REQUIRE_FALSE(before_init.contains("completions"));
    REQUIRE_FALSE(before_discover.contains("completions"));
    // Without a completion handler the method does not exist (as before).
    const json req = complete_request(prompt_ref("brew"), "style", "p");
    REQUIRE_EQ(error_code(run_dispatch(req, state)), -32601);

    add_completing_plugin(state);
    json after_init = run_dispatch(init, state)["result"]["capabilities"];
    json after_discover = run_dispatch(discover, state)["result"]["capabilities"];
    REQUIRE_EQ(after_init["completions"], json::object());
    REQUIRE_EQ(after_discover["completions"], json::object());
}

TEST_CASE("completion: prompt argument suggestions in both revisions") {
    McpServerState state;
    add_completing_plugin(state);
    for (bool modern : {false, true}) {
        const json req = complete_request(prompt_ref("brew"), "style", "p", modern);
        json res = run_dispatch(req, state);
        json c = completion_of(res);
        REQUIRE_EQ(c["values"], json::array({"Pilsner", "Porter", "Pale Ale"}));
        REQUIRE_EQ(c["total"].get<int>(), 3);
        REQUIRE_FALSE(c["hasMore"].get<bool>());
        if (modern) REQUIRE_EQ(res["result"]["resultType"].get<std::string>(), std::string("complete"));
    }
    // An argument without a handler: no suggestions, not an error.
    const json notes = complete_request(prompt_ref("brew"), "notes", "a");
    json c = completion_of(run_dispatch(notes, state));
    REQUIRE_EQ(c["values"], json::array());
    REQUIRE_EQ(c["total"].get<int>(), 0);
}

TEST_CASE("completion: handler gets the value, context.arguments and the request context") {
    McpServerState state;
    add_completing_plugin(state);
    const json req = complete_request(prompt_ref("brew"), "echo", "abc", true, {{"style", "Stout"}, {"n", 5}});
    json c = completion_of(run_dispatch(req, state));
    REQUIRE_EQ(c["values"], json::array({"abc", kModern, "Stout"}));
}

TEST_CASE("completion: template variable suggestions are capped at 100 with total and hasMore") {
    McpServerState state;
    add_completing_plugin(state);
    const json req = complete_request(template_ref("brew://batch/{batch}/step/{step}"), "batch", "");
    json c = completion_of(run_dispatch(req, state));
    REQUIRE_EQ(c["values"].size(), std::size_t(100));
    REQUIRE_EQ(c["values"][0].get<std::string>(), std::string("batch-0"));
    REQUIRE_EQ(c["total"].get<int>(), 150);
    REQUIRE(c["hasMore"].get<bool>());
    // A variable of the template without a handler: empty.
    const json step = complete_request(template_ref("brew://batch/{batch}/step/{step}"), "step", "");
    REQUIRE_EQ(completion_of(run_dispatch(step, state))["values"], json::array());
}

TEST_CASE("completion: unknown references and malformed params are -32602") {
    McpServerState state;
    add_completing_plugin(state);
    const json cases[] = {
        complete_request(prompt_ref("nope"), "style", "p"),
        complete_request(prompt_ref("brew"), "nope", "p"),
        complete_request(template_ref("brew://other/{x}"), "x", ""),
        complete_request(template_ref("brew://batch/{batch}/step/{step}"), "nope", ""),
        complete_request({{"type", "ref/tool"}, {"name", "brew"}}, "style", "p"),
        rpc("completion/complete", {{"ref", prompt_ref("brew")}}),
        rpc("completion/complete", {{"ref", prompt_ref("brew")}, {"argument", {{"name", "style"}, {"value", 5}}}}),
        rpc("completion/complete", {{"argument", {{"name", "style"}, {"value", "p"}}}}),
    };
    for (const json& req : cases) {
        REQUIRE_EQ(error_code(run_dispatch(req, state)), -32602);
    }
    // Unknown prompt in the 2026-07-28 revision too.
    const json modern = complete_request(prompt_ref("nope"), "style", "p", true);
    REQUIRE_EQ(error_code(run_dispatch(modern, state)), -32602);
}

TEST_CASE("resources/read of an unknown URI: -32002 (2025-11-25) / -32602 (2026-07-28), data.uri in both") {
    McpServerState state;
    const std::string uri = "missing://nothing";
    const json legacy = rpc("resources/read", {{"uri", uri}});
    const json modern = rpc("resources/read", {{"uri", uri}}, true);
    json legacy_res = run_dispatch(legacy, state);
    json modern_res = run_dispatch(modern, state);
    REQUIRE_EQ(error_code(legacy_res), -32002);
    REQUIRE_EQ(error_code(modern_res), -32602);
    REQUIRE_EQ(legacy_res["error"]["data"]["uri"].get<std::string>(), uri);
    REQUIRE_EQ(modern_res["error"]["data"]["uri"].get<std::string>(), uri);
}

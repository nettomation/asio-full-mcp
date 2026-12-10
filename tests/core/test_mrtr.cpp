// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "dispatcher.hpp"
#include "asio_full_mcp/testing/access_tokens.hpp"
#include "asio_full_mcp/oauth_provider.hpp"
#if !MRTR_RED_RUN
#include "input_required.hpp"
#include "asio_full_mcp/testing/test_env.hpp"
#endif

#include <cstdlib>
#include <map>

// MCP 2026-07-28 Multi Round-Trip Requests (basic/patterns/mrtr): a tool asks
// the user with ctx.elicit() as before; for a 2026-07-28 request the server
// answers with an InputRequiredResult and finishes the call when the client
// retries with inputResponses + requestState. 2025-11-25 sessions keep
// elicitation/create (test_elicitation.cpp, test_integration_*.cpp).
// With test-local tools and the greet_me example.

namespace {

const std::string kModern = "2026-07-28";
const json kFormCaps = {{"elicitation", {{"form", json::object()}}}};

struct KeyEnv {
    KeyEnv() { asio_full_mcp::testing::set_env("MCP_OAUTH_TOKEN_KEY", std::string(64, 'd').c_str()); }  // test-only key
    ~KeyEnv() { asio_full_mcp::testing::unset_env("MCP_OAUTH_TOKEN_KEY"); }
};

// An access token of the core OAuth server for the signed-in `user`.
std::string user_token(const std::string& user) {
    return asio_full_mcp::testing::make_access_token({{"user", user}}, {.valid_for = std::chrono::seconds(600)});
}

json modern_call(const std::string& tool, json args, json caps = kFormCaps, json extra = json::object(), int id = 1) {
    json params = {{"name", tool}, {"arguments", std::move(args)}};
    params["_meta"] = {{"io.modelcontextprotocol/protocolVersion", kModern},
                       {"io.modelcontextprotocol/clientCapabilities", std::move(caps)}};
    params.update(extra);
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"}, {"params", std::move(params)}};
}

// Whole JSON-RPC response. Modern requests have no session.
json dispatch(const McpServerState& state, const json& req, const std::string& token = "",
              ToolContext::ElicitCallback elicit = nullptr, const std::string& session = "") {
    net::io_context ioc;
    json out;
    net::co_spawn(ioc, dispatch_mcp_request(req, state, nullptr, session, token, std::move(elicit)),
                  [&](std::exception_ptr e, json r) { if (e) std::rethrow_exception(e); out = std::move(r); });
    ioc.run();
    return out;
}

std::string text_of(const json& result) {
    json r = result;
    return r["content"][0]["text"].get<std::string>();
}

// The single input request of an InputRequiredResult: {key, request}.
std::pair<std::string, json> only_input_request(const json& result) {
    json r = result;
    REQUIRE_EQ(r["resultType"].get<std::string>(), std::string("input_required"));
    REQUIRE(r["inputRequests"].is_object());
    REQUIRE_EQ(r["inputRequests"].size(), std::size_t(1));
    REQUIRE(r["requestState"].is_string());
    auto it = r["inputRequests"].begin();
    return {it.key(), it.value()};
}

json retry_params(const json& asked_result, json answer) {
    json r = asked_result;
    const auto [key, request] = only_input_request(r);
    return {{"inputResponses", {{key, std::move(answer)}}}, {"requestState", r["requestState"]}};
}

const json kYes = {{"action", "accept"}, {"content", {{"confirm", true}}}};

// A test-local plugin: "fake_switch" (and its twin "fake_switch_other") asks
// "Really switch <id>?" before it acts, like a plugin's confirmation of a
// device write. switched() records what was done.
std::map<std::string, bool>& switched() {
    static std::map<std::string, bool> on;
    return on;
}

void register_fake_switch(McpServerState& state, const std::string& name) {
    state.tools.register_tool({
        .name = name,
        .description = "Switches a thing on after the user confirms",
        .input_schema = {{"type", "object"},
                         {"properties", {{"id", {{"type", "string"}}}, {"state", {{"type", "boolean"}}}}},
                         {"required", json::array({"id", "state"})}},
        .handler = [](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
            const std::string id = args.at("id").get<std::string>();
            const json schema = {{"type", "object"},
                                 {"properties", {{"confirm", {{"type", "boolean"}}}}},
                                 {"required", json::array({"confirm"})}};
            ElicitResult answer = co_await ctx.elicit("Really switch " + id + "?", schema);
            if (!answer.accepted() || !answer.content.value("confirm", false)) {
                co_return ToolRegistry::make_text_result(id + " was NOT switched (" + answer.action + ").", true);
            }
            switched()[id] = args.at("state").get<bool>();
            co_return ToolRegistry::make_text_result("true");
        },
    });
}

std::shared_ptr<McpServerState> make_switch_server() {
    switched().clear();
    auto state = asio_full_mcp::testing::make_server();
    register_fake_switch(*state, "fake_switch");
    register_fake_switch(*state, "fake_switch_other");
    return state;
}

bool is_switched(const std::string& id) {
    auto it = switched().find(id);
    return it != switched().end() && it->second;
}

} // namespace

TEST_CASE("MRTR: never elicitation/create to a 2026-07-28 client, never MRTR to a 2025-11-25 one") {
    auto state = asio_full_mcp::testing::make_server();
    int sent = 0;
    ToolContext::ElicitCallback legacy = [&](std::string, json) -> net::awaitable<ElicitResult> {
        ++sent;
        co_return ElicitResult{"accept", {{"name", "Ada"}}};
    };
    json r = dispatch(*state, modern_call("greet_me", json::object()), "", legacy)["result"];
    REQUIRE_EQ(sent, 0);
    only_input_request(r);

    // A legacy request (no protocolVersion in _meta) uses the callback,
    // i.e. elicitation/create, and gets a plain result.
    json legacy_req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                       {"params", {{"name", "greet_me"}, {"arguments", json::object()}}}};
    r = dispatch(*state, legacy_req, "", legacy, "s")["result"];
    REQUIRE_EQ(sent, 1);
    REQUIRE_EQ(text_of(r), std::string("Hello, Ada!"));
    REQUIRE_FALSE(r.contains("resultType"));
    REQUIRE_FALSE(r.contains("inputRequests"));
}

TEST_CASE("MRTR: greet_me over a retry - accept, decline, cancel, invalid answer") {
    auto state = asio_full_mcp::testing::make_server();
    json first = dispatch(*state, modern_call("greet_me", json::object()))["result"];
    const auto [key, request] = only_input_request(first);
    json req = request;
    REQUIRE_EQ(req["params"]["message"].get<std::string>(), std::string("What is your name?"));
    REQUIRE_FALSE(first["requestState"].get<std::string>().find("What") != std::string::npos);  // opaque

    auto retry = [&](json answer) {
        return dispatch(*state, modern_call("greet_me", json::object(), kFormCaps, retry_params(first, answer), 2))["result"];
    };
    REQUIRE_EQ(text_of(retry({{"action", "accept"}, {"content", {{"name", "Ada"}}}})), std::string("Hello, Ada!"));
    REQUIRE(text_of(retry({{"action", "decline"}})).find("(decline)") != std::string::npos);
    REQUIRE(text_of(retry({{"action", "cancel"}})).find("(cancel)") != std::string::npos);
    // Answers that don't match the schema or the result type count as cancel (as for elicitation/create).
    REQUIRE(text_of(retry({{"action", "accept"}, {"content", {{"name", 5}}}})).find("(cancel)") != std::string::npos);
    REQUIRE(text_of(retry({{"action", "maybe"}})).find("(cancel)") != std::string::npos);
    // An answer that is not an object is a malformed InputResponses: -32602.
    json bad = dispatch(*state, modern_call("greet_me", json::object(), kFormCaps, retry_params(first, "yes"), 2));
    REQUIRE_EQ(bad["error"]["code"].get<int>(), -32602);
    // The same state works again within its lifetime (not single-use, see input_required.hpp).
    REQUIRE_EQ(text_of(retry({{"action", "accept"}, {"content", {{"name", "Bo"}}}})), std::string("Hello, Bo!"));
}

TEST_CASE("MRTR: a 2026-07-28 client with URL-mode elicitation only is not asked") {
    auto open = asio_full_mcp::testing::make_server();
    json r = dispatch(*open, modern_call("greet_me", json::object(), {{"elicitation", {{"url", json::object()}}}}))["result"];
    REQUIRE(text_of(r).find("can't ask") != std::string::npos);
}

TEST_CASE("MRTR: a retry without the answer is asked again") {
    KeyEnv env;
    auto state = make_switch_server();
    const std::string token = user_token("ada");
    const json args = {{"id", "lamp"}, {"state", true}};
    json first = dispatch(*state, modern_call("fake_switch", args), token)["result"];
    json fs = first;
    REQUIRE_FALSE(is_switched("lamp"));
    // State but no inputResponses, or answers for another key.
    for (const json& extra : {json{{"requestState", fs["requestState"]}},
                              json{{"requestState", fs["requestState"]}, {"inputResponses", json::object()}},
                              json{{"requestState", fs["requestState"]}, {"inputResponses", {{"other", kYes}}}},
                              // Answers without the state they belong to are not trusted.
                              json{{"inputResponses", {{only_input_request(first).first, kYes}}}}}) {
        json r = dispatch(*state, modern_call("fake_switch", args, kFormCaps, extra, 2), token)["result"];
        only_input_request(r);
        REQUIRE_FALSE(is_switched("lamp"));
    }
    // inputResponses that are not an InputResponses object: protocol error.
    json bad = dispatch(*state, modern_call("fake_switch", args, kFormCaps,
                                            {{"requestState", fs["requestState"]}, {"inputResponses", "yes"}}, 2), token);
    REQUIRE_EQ(bad["error"]["code"].get<int>(), -32602);
    REQUIRE_FALSE(is_switched("lamp"));
    // The answer with its state: done.
    json ok = dispatch(*state, modern_call("fake_switch", args, kFormCaps, retry_params(first, kYes), 3), token)["result"];
    REQUIRE_EQ(text_of(ok), std::string("true"));
    REQUIRE(is_switched("lamp"));
}

TEST_CASE("MRTR: wrong, tampered, foreign or mismatched requestState is rejected before the tool runs") {
    KeyEnv env;
    auto state = make_switch_server();
    const std::string token = user_token("ada");
    const std::string other = user_token("bo");  // another signed-in user = another principal
    const json args = {{"id", "lamp"}, {"state", true}};
    json first = dispatch(*state, modern_call("fake_switch", args), token)["result"];
    json params = retry_params(first, kYes);
    std::string st = params["requestState"].get<std::string>();
    std::string tampered = st;
    tampered[tampered.size() / 2] = tampered[tampered.size() / 2] == 'A' ? 'B' : 'A';

    auto rejected = [&](const json& req, const std::string& tok) {
        json r = dispatch(*state, req, tok);
        REQUIRE(r.contains("error"));
        REQUIRE_EQ(r["error"]["code"].get<int>(), -32602);
        REQUIRE(r["error"]["message"].get<std::string>().find("requestState") != std::string::npos);
    };
    auto with_state = [&](std::string s) { json p = params; p["requestState"] = std::move(s); return p; };
    rejected(modern_call("fake_switch", args, kFormCaps, with_state("garbage")), token);
    rejected(modern_call("fake_switch", args, kFormCaps, with_state(tampered)), token);
    rejected(modern_call("fake_switch", args, kFormCaps, with_state("")), token);
    json not_string = params; not_string["requestState"] = 5;
    rejected(modern_call("fake_switch", args, kFormCaps, not_string), token);
    // Foreign: another principal (other user, an unsealed token, or no token at all).
    rejected(modern_call("fake_switch", args, kFormCaps, params), other);
    rejected(modern_call("fake_switch", args, kFormCaps, params), "not-a-sealed-token");
    rejected(modern_call("fake_switch", args, kFormCaps, params), "");
    // Another tool or other arguments than the ones that were asked about.
    rejected(modern_call("fake_switch_other", args, kFormCaps, params), token);
    rejected(modern_call("fake_switch", {{"id", "heater"}, {"state", true}}, kFormCaps, params), token);
    // An OAuth access token is no requestState (and vice versa).
    rejected(modern_call("fake_switch", args, kFormCaps, with_state(token)), token);
    REQUIRE_FALSE(mcp_oauth::subject_from_access_token(st, mcp_oauth::now_seconds()).has_value());
    REQUIRE(switched().empty());  // the tool never acted

    // The rightful retry still works.
    json ok = dispatch(*state, modern_call("fake_switch", args, kFormCaps, params, 3), token)["result"];
    REQUIRE_EQ(text_of(ok), std::string("true"));
    REQUIRE(is_switched("lamp"));
    REQUIRE_FALSE(is_switched("heater"));
}

#if !MRTR_RED_RUN
TEST_CASE("MRTR: expired requestState is rejected; the state is bound to principal, request and question") {
    auto state = asio_full_mcp::testing::make_server();
    const long long now = mcp_oauth::now_seconds();
    json first = dispatch(*state, modern_call("greet_me", json::object()))["result"];
    const auto [key, request] = only_input_request(first);
    json st = mcp_mrtr::open_state(first["requestState"].get<std::string>(), now);
    REQUIRE(st.is_object());
    REQUIRE(st["exp"].get<long long>() > now);
    REQUIRE(st["exp"].get<long long>() <= now + mcp_mrtr::kStateTtlSeconds + 1);

    // Same claims, expired.
    st["exp"] = now - 1;
    const std::string expired = mcp_mrtr::seal_state(st);
    REQUIRE(!expired.empty());
    REQUIRE(mcp_mrtr::open_state(expired, now).is_null());
    json r = dispatch(*state, modern_call("greet_me", json::object(), kFormCaps,
                                          {{"requestState", expired},
                                           {"inputResponses", {{key, {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}}}}, 2));
    REQUIRE_EQ(r["error"]["code"].get<int>(), -32602);

    // A state whose question differs from what the tool asks now: the
    // answer is not used, the question is asked again.
    st["exp"] = now + 60;
    st["q"][key] = "another question";
    const std::string other_q = mcp_mrtr::seal_state(st);
    r = dispatch(*state, modern_call("greet_me", json::object(), kFormCaps,
                                     {{"requestState", other_q},
                                      {"inputResponses", {{key, {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}}}}, 3))["result"];
    only_input_request(r);
}

TEST_CASE("MRTR: requestState key is separate from the OAuth token key and works without one") {
    asio_full_mcp::testing::unset_env("MCP_OAUTH_TOKEN_KEY");
    auto state = asio_full_mcp::testing::make_server();
    json first = dispatch(*state, modern_call("greet_me", json::object()))["result"];
    json r = dispatch(*state, modern_call("greet_me", json::object(), kFormCaps,
                                          retry_params(first, {{"action", "accept"}, {"content", {{"name", "Ada"}}}}), 2))["result"];
    REQUIRE_EQ(text_of(r), std::string("Hello, Ada!"));
}


namespace {

// A test-local tool that asks a form question, a sampling request and the
// roots in one round (caller-chosen keys), and "brew_prompt", a prompt that
// asks one question. asked_tool_runs counts complete runs.
int& complete_runs() {
    static int n = 0;
    return n;
}

const json kNameSchema = {{"type", "object"}, {"properties", {{"name", {{"type", "string"}}}}},
                          {"required", json::array({"name"})}};
const json kAllCaps = {{"elicitation", {{"form", json::object()}}}, {"sampling", json::object()},
                       {"roots", json::object()}};
const json kSampled = {{"role", "assistant"}, {"content", {{"type", "text"}, {"text", "Hi"}}}, {"model", "m"}};
const json kRoots = {{"roots", json::array({{{"uri", "file:///r"}}})}};
const json kAda = {{"action", "accept"}, {"content", {{"name", "Ada"}}}};

std::shared_ptr<McpServerState> make_ask_server() {
    complete_runs() = 0;
    auto state = asio_full_mcp::testing::make_server();
    state->tools.register_tool({
        .name = "ask_three",
        .description = "Asks three things at once",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            std::vector<InputRequest> q;
            q.push_back(InputRequest::elicitation("Name?", kNameSchema, "name"));
            q.push_back(InputRequest::sampling({{"messages", json::array()}, {"maxTokens", 5}}, "llm"));
            q.push_back(InputRequest::roots("roots"));
            auto answers = co_await ctx.ask(std::move(q));
            std::string actions;
            for (const auto& a : answers) actions += (actions.empty() ? "" : ",") + a.action;
            bool all = true;
            for (const auto& a : answers) all = all && a.accepted();
            if (all) ++complete_runs();
            co_return ToolRegistry::make_text_result(actions);
        },
    });
    state->tools.register_tool({
        .name = "ask_twice_same_key",
        .description = "A handler bug: one key for two different questions",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            co_await ctx.elicit("Name?", kNameSchema, "k");
            co_await ctx.elicit("Other?", kNameSchema, "k");
            co_return ToolRegistry::make_text_result("unreachable");
        },
    });
    state->tools.register_tool({
        .name = "ask_legacy_kinds",
        .description = "sample() and list_roots() results",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            InputResult s = co_await ctx.sample({{"messages", json::array()}, {"maxTokens", 5}});
            InputResult r = co_await ctx.list_roots();
            co_return ToolRegistry::make_text_result(s.action + "," + r.action + "," +
                                                     (ctx.can_ask(kSamplingMethod) ? "s" : "-") +
                                                     (ctx.can_ask(kRootsMethod) ? "r" : "-"));
        },
    });
    state->prompts.register_prompt({
        .name = "brew_prompt",
        .description = "Asks for a name first",
        .arguments = {{.name = "style", .description = "Style", .required = false}},
        .handler = [](const PromptArgumentsMap&, const ToolContext& ctx) -> net::awaitable<PromptResult> {
            ElicitResult a = co_await ctx.elicit("Name?", kNameSchema);
            co_return PromptResult{.description = "", .messages = {PromptMessage::user_text(
                a.accepted() ? "Hello " + a.content["name"].get<std::string>() : "no name (" + a.action + ")")}};
        },
    });
    return state;
}

json modern_prompt(const std::string& name, json args, json extra = json::object(), int id = 1) {
    json params = {{"name", name}, {"arguments", std::move(args)}};
    params["_meta"] = {{"io.modelcontextprotocol/protocolVersion", kModern},
                       {"io.modelcontextprotocol/clientCapabilities", kFormCaps}};
    params.update(extra);
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", "prompts/get"}, {"params", std::move(params)}};
}

} // namespace

TEST_CASE("MRTR: several input requests of all three kinds in one round, under caller-chosen keys") {
    auto state = make_ask_server();
    json first = dispatch(*state, modern_call("ask_three", json::object(), kAllCaps))["result"];
    REQUIRE_EQ(first["resultType"].get<std::string>(), std::string("input_required"));
    REQUIRE_EQ(first["inputRequests"].size(), std::size_t(3));
    REQUIRE_EQ(first["inputRequests"]["name"]["method"].get<std::string>(), std::string("elicitation/create"));
    REQUIRE_EQ(first["inputRequests"]["llm"]["method"].get<std::string>(), std::string("sampling/createMessage"));
    REQUIRE_EQ(first["inputRequests"]["roots"]["method"].get<std::string>(), std::string("roots/list"));
    REQUIRE_EQ(complete_runs(), 0);

    // Partly answered: only the missing ones are asked again; the given
    // answer rides in the new state.
    json partial = dispatch(*state, modern_call("ask_three", json::object(), kAllCaps,
                                                {{"requestState", first["requestState"]},
                                                 {"inputResponses", {{"name", kAda}}}}, 2))["result"];
    REQUIRE_EQ(partial["inputRequests"].size(), std::size_t(2));
    REQUIRE_FALSE(partial["inputRequests"].contains("name"));
    json done = dispatch(*state, modern_call("ask_three", json::object(), kAllCaps,
                                             {{"requestState", partial["requestState"]},
                                              {"inputResponses", {{"llm", kSampled}, {"roots", kRoots}}}}, 3))["result"];
    REQUIRE_EQ(text_of(done), std::string("accept,accept,accept"));
    REQUIRE_EQ(complete_runs(), 1);

    // Malformed sampling/roots answers count as cancel.
    done = dispatch(*state, modern_call("ask_three", json::object(), kAllCaps,
                                        {{"requestState", first["requestState"]},
                                         {"inputResponses", {{"name", kAda}, {"llm", {{"text", "x"}}},
                                                             {"roots", {{"roots", "x"}}}}}}, 4))["result"];
    REQUIRE_EQ(text_of(done), std::string("accept,cancel,cancel"));
}

TEST_CASE("MRTR: only methods the request declared are asked; the rest are unsupported") {
    auto state = make_ask_server();
    json r = dispatch(*state, modern_call("ask_three", json::object(), {{"sampling", json::object()}}))["result"];
    REQUIRE_EQ(r["inputRequests"].size(), std::size_t(1));
    REQUIRE(r["inputRequests"].contains("llm"));
    r = dispatch(*state, modern_call("ask_three", json::object(), json::object()))["result"];
    REQUIRE_EQ(r["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(text_of(r), std::string("unsupported,unsupported,unsupported"));
    r = dispatch(*state, modern_call("ask_legacy_kinds", json::object(), kAllCaps))["result"];
    REQUIRE_EQ(r["inputRequests"].size(), std::size_t(2));
    REQUIRE(r["inputRequests"].contains("sample-1"));
    REQUIRE(r["inputRequests"].contains("roots-2"));
}

TEST_CASE("MRTR: answers sent up front count only for require_asked = false; bad values are -32602") {
    auto state = make_ask_server();
    // ask_three uses the default (require_asked): an unasked answer is not used.
    json r = dispatch(*state, modern_call("ask_three", json::object(), kAllCaps,
                                          {{"inputResponses", {{"name", kAda}, {"llm", kSampled}, {"roots", kRoots}}}}))["result"];
    REQUIRE_EQ(r["inputRequests"].size(), std::size_t(3));
    REQUIRE_EQ(complete_runs(), 0);
    // Not an object: malformed InputResponses, before the tool runs.
    json bad = dispatch(*state, modern_call("ask_three", json::object(), kAllCaps,
                                            {{"inputResponses", {{"name", 12345}}}}));
    REQUIRE_EQ(bad["error"]["code"].get<int>(), -32602);
    bad = dispatch(*state, modern_call("ask_three", json::object(), kAllCaps, {{"inputResponses", nullptr}}));
    REQUIRE_EQ(bad["error"]["code"].get<int>(), -32602);
}

TEST_CASE("MRTR: a key reused for a different question is a handler error") {
    auto state = make_ask_server();
    json r = dispatch(*state, modern_call("ask_twice_same_key", json::object()));
    REQUIRE_EQ(r["error"]["code"].get<int>(), -32603);
}

TEST_CASE("MRTR: prompts/get asks over MRTR; its state is bound to the prompt and its arguments") {
    KeyEnv env;
    auto state = make_ask_server();
    const std::string token = user_token("ada");
    json first = dispatch(*state, modern_prompt("brew_prompt", {{"style", "short"}}), token)["result"];
    const auto [key, request] = only_input_request(first);
    REQUIRE_EQ(key, std::string("elicit-1"));
    json answer = {{"requestState", first["requestState"]}, {"inputResponses", {{key, kAda}}}};
    json done = dispatch(*state, modern_prompt("brew_prompt", {{"style", "short"}}, answer, 2), token)["result"];
    REQUIRE_EQ(done["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(done["messages"][0]["content"]["text"].get<std::string>(), std::string("Hello Ada"));
    // Other arguments, another caller, or the state on a tools/call: rejected.
    REQUIRE_EQ(dispatch(*state, modern_prompt("brew_prompt", {{"style", "long"}}, answer, 3), token)["error"]["code"].get<int>(), -32602);
    REQUIRE_EQ(dispatch(*state, modern_prompt("brew_prompt", {{"style", "short"}}, answer, 4), user_token("bo"))["error"]["code"].get<int>(), -32602);
    REQUIRE_EQ(dispatch(*state, modern_call("greet_me", json::object(), kFormCaps, answer, 5), token)["error"]["code"].get<int>(), -32602);
}

// Without a client-request callback (the session declared neither sampling
// nor roots) a 2025-11-25 sample()/list_roots() is unsupported; with one, see
// test_elicitation.cpp.
TEST_CASE("MRTR: 2025-11-25 keeps elicitation/create; sampling/roots without the capability and prompt questions are unsupported") {
    auto state = make_ask_server();
    int sent = 0;
    ToolContext::ElicitCallback legacy = [&](std::string message, json) -> net::awaitable<ElicitResult> {
        ++sent;
        REQUIRE_EQ(message, std::string("Name?"));
        co_return ElicitResult{"accept", {{"name", "Ada"}}};
    };
    auto legacy_req = [](const std::string& method, const std::string& name) {
        return json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method},
                    {"params", {{"name", name}, {"arguments", json::object()}}}};
    };
    json r = dispatch(*state, legacy_req("tools/call", "ask_three"), "", legacy, "s")["result"];
    REQUIRE_EQ(text_of(r), std::string("accept,unsupported,unsupported"));
    REQUIRE_EQ(sent, 1);
    r = dispatch(*state, legacy_req("tools/call", "ask_legacy_kinds"), "", legacy, "s")["result"];
    REQUIRE_EQ(text_of(r), std::string("unsupported,unsupported,--"));
    r = dispatch(*state, legacy_req("prompts/get", "brew_prompt"), "", legacy, "s")["result"];
    REQUIRE_EQ(r["messages"][0]["content"]["text"].get<std::string>(), std::string("no name (unsupported)"));
    REQUIRE_EQ(sent, 1);
}

#endif

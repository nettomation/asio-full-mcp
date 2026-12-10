// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "dispatcher.hpp"
#include "request_context_parse.hpp"
#include "rpc_session.hpp"

// Per-request _meta validation of revision 2026-07-28 (spec basic,
// "Per-request protocol fields") and MissingRequiredClientCapabilityError:
//   - a 2026-07-28 request without _meta, without the _meta protocolVersion
//     or without clientCapabilities is malformed: -32602, HTTP 400;
//   - a tool's required_client_capabilities (or a thrown
//     MissingRequiredClientCapability) the client did not declare: -32021
//     with data.requiredCapabilities, HTTP 400 for 2026-07-28; sessions of
//     older revisions check the capabilities from `initialize` the same way.
// Requests without any 2026-07-28 marker (no header, no _meta version) stay
// session-era requests and are not checked for _meta.

using namespace asio_full_mcp::testing::oauth;

namespace {

const std::string kModern = "2026-07-28";
const json kSampling = {{"sampling", json::object()}};

json run_dispatch(const json& req, const McpServerState& state, const std::string& session = "") {
    net::io_context ioc;
    json out;
    net::co_spawn(ioc, dispatch_mcp_request(req, state, nullptr, session),
                  [&](std::exception_ptr e, json r) { if (e) std::rethrow_exception(e); out = std::move(r); });
    ioc.run();
    return out;
}

json meta(json caps = json::object()) {
    return {{"io.modelcontextprotocol/protocolVersion", kModern},
            {"io.modelcontextprotocol/clientInfo", {{"name", "probe"}, {"version", "1"}}},
            {"io.modelcontextprotocol/clientCapabilities", std::move(caps)}};
}

json rpc(int id, const std::string& method, json params = json::object()) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

json call(int id, const std::string& tool, json params_meta) {
    json params = {{"name", tool}, {"arguments", json::object()}};
    if (!params_meta.is_null()) params["_meta"] = std::move(params_meta);
    return rpc(id, "tools/call", std::move(params));
}

int code_of(const json& response) {
    json r = response;
    return r.contains("error") ? r["error"]["code"].get<int>() : 0;
}

// The headers a 2026-07-28 client sends for `body` (header version 2026-07-28
// even when the body lacks it: that is what the malformed cases look like).
std::map<std::string, std::string> modern_headers(const json& body) {
    std::map<std::string, std::string> h = {{"Accept", "application/json, text/event-stream"},
                                            {"MCP-Protocol-Version", kModern},
                                            {"Mcp-Method", body.value("method", "")}};
    if (body.contains("params") && body["params"].contains("name")) h["Mcp-Name"] = body["params"]["name"].get<std::string>();
    return h;
}

http::response<http::string_body> post(LoopbackServer& server, const json& body,
                                       const std::map<std::string, std::string>& headers) {
    return server.request(http::verb::post, "/mcp", body.dump(), "application/json", headers);
}

std::vector<json> run_rpc_text(const McpServerState& state, const std::string& text) {
    net::io_context ioc;
    std::vector<json> sent;
    RpcSink sink = [&sent](json m) -> net::awaitable<void> { sent.push_back(std::move(m)); co_return; };
    net::co_spawn(ioc, handle_rpc_text(text, state, sink, "stdio-1", ""), net::detached);
    ioc.run();
    return sent;
}

#ifndef META_RED_RUN
// A tool that needs sampling; counts its runs.
void add_sampling_tool(McpServerState& state, std::shared_ptr<int> runs, bool streams = false) {
    state.tools.register_tool({
        .name = "needs_sampling",
        .description = "Needs the sampling client capability",
        .input_schema = {{"type", "object"}},
        .streams_progress = streams,
        .handler = [runs](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            ++*runs;
            co_await ctx.report_progress(1, 1, "done");
            co_return ToolRegistry::make_text_result("ran");
        },
        .required_client_capabilities = kSampling
    });
}

// A tool that needs roots only when asked to, by throwing.
void add_throwing_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "maybe_roots",
        .description = "Needs roots when use_roots is true",
        .input_schema = {{"type", "object"}, {"properties", {{"use_roots", {{"type", "boolean"}}}}}},
        .handler = [](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
            if (args.value("use_roots", false)) {
                json missing = missing_client_capabilities({{"roots", json::object()}},
                                                           ctx.request().client_capabilities);
                if (!missing.empty()) throw MissingRequiredClientCapability(missing);
            }
            co_return ToolRegistry::make_text_result("ok");
        }
    });
}
#endif

} // namespace

// ---------------------------------------------------------------------------
// _meta validation (dispatcher: every transport)
// ---------------------------------------------------------------------------

TEST_CASE("meta validation: 2026-07-28 without clientCapabilities is Invalid params (-32602)") {
    McpServerState state;
    json m = meta();
    m.erase("io.modelcontextprotocol/clientCapabilities");
    json res = run_dispatch(rpc(41, "tools/list", {{"_meta", m}}), state);
    REQUIRE_EQ(code_of(res), -32602);
    REQUIRE_EQ(res["id"].get<int>(), 41);
    REQUIRE(res["error"]["message"].get<std::string>().find("clientCapabilities") != std::string::npos);
    REQUIRE_FALSE(res.contains("result"));

    // Present but not an object: also malformed.
    for (const json& bad : {json(nullptr), json::array(), json("sampling"), json(5)}) {
        m["io.modelcontextprotocol/clientCapabilities"] = bad;
        REQUIRE_EQ(code_of(run_dispatch(rpc(42, "server/discover", {{"_meta", m}}), state)), -32602);
    }

    // clientInfo is optional (a SHOULD), and {} capabilities are fine.
    json no_info = meta();
    no_info.erase("io.modelcontextprotocol/clientInfo");
    json ok = run_dispatch(rpc(43, "server/discover", {{"_meta", no_info}}), state);
    REQUIRE(ok.contains("result"));
    REQUIRE(run_dispatch(rpc(44, "tools/list", {{"_meta", meta()}}), state).contains("result"));

    // An unsupported version stays UnsupportedProtocolVersionError (-32022).
    json old = meta();
    old["io.modelcontextprotocol/protocolVersion"] = "1900-01-01";
    REQUIRE_EQ(code_of(run_dispatch(rpc(45, "tools/list", {{"_meta", old}}), state)), -32022);
}

TEST_CASE("meta validation: requests without a 2026-07-28 version are session-era and not checked") {
    McpServerState state;
    // No _meta at all, _meta without protocolVersion (e.g. only a
    // progressToken), or a legacy version: served as before.
    for (const json& params : {json::object(), json{{"_meta", {{"progressToken", "t"}}}},
                               json{{"_meta", {{"io.modelcontextprotocol/protocolVersion", "2025-11-25"}}}}}) {
        json res = run_dispatch(rpc(1, "tools/list", params), state);
        REQUIRE(res.contains("result"));
        REQUIRE_FALSE(res["result"].contains("resultType"));  // legacy result shape
    }
}

#ifndef META_RED_RUN
TEST_CASE("meta validation: parse_request_context reports the malformed field") {
    McpServerState state;
    json m = meta();
    m.erase("io.modelcontextprotocol/clientCapabilities");
    auto parsed = parse_request_context(rpc(1, "tools/list", {{"_meta", m}}), state.sessions, "");
    REQUIRE(std::holds_alternative<InvalidRequestMeta>(parsed));
    REQUIRE(request_context_error(json(1), parsed).has_value());
    auto good = parse_request_context(rpc(1, "tools/list", {{"_meta", meta(kSampling)}}), state.sessions, "");
    REQUIRE(std::holds_alternative<RequestContext>(good));
    REQUIRE_EQ(std::get<RequestContext>(good).client_capabilities, kSampling);
    REQUIRE(!request_context_error(json(1), good).has_value());
}

// ---------------------------------------------------------------------------
// Required client capabilities (dispatcher)
// ---------------------------------------------------------------------------

TEST_CASE("required capabilities: missing_client_capabilities compares top-level names") {
    REQUIRE_EQ(missing_client_capabilities(json::object(), json::object()), json::object());
    REQUIRE_EQ(missing_client_capabilities(kSampling, kSampling), json::object());
    REQUIRE_EQ(missing_client_capabilities(kSampling, json::object()), kSampling);
    const json both = {{"sampling", json::object()}, {"roots", {{"listChanged", true}}}};
    const json roots_only = {{"roots", {{"listChanged", true}}}};
    REQUIRE_EQ(missing_client_capabilities(both, kSampling), roots_only);
    REQUIRE_EQ(missing_client_capabilities(both, json(nullptr)), both);
}

TEST_CASE("required capabilities: 2026-07-28 call without the capability gets -32021 and the tool does not run") {
    McpServerState state;
    auto runs = std::make_shared<int>(0);
    add_sampling_tool(state, runs);

    json res = run_dispatch(call(9, "needs_sampling", meta()), state);
    const json expected = {
        {"jsonrpc", "2.0"}, {"id", 9},
        {"error", {{"code", -32021},
                   {"message", "Server requires the sampling capability for this request"},
                   {"data", {{"requiredCapabilities", kSampling}}}}}};
    REQUIRE_EQ(res, expected);
    REQUIRE_EQ(*runs, 0);

    // Declared: the tool runs.
    json ok = run_dispatch(call(10, "needs_sampling", meta(kSampling)), state);
    REQUIRE_EQ(ok["result"]["content"][0]["text"].get<std::string>(), std::string("ran"));
    REQUIRE_EQ(*runs, 1);

    // tools/list still lists it; other tools are unaffected.
    REQUIRE(run_dispatch(rpc(11, "tools/list", {{"_meta", meta()}}), state).contains("result"));
}

TEST_CASE("required capabilities: session-era calls check the capabilities from initialize") {
    McpServerState state;
    auto runs = std::make_shared<int>(0);
    add_sampling_tool(state, runs);
    const std::string with = state.sessions.create_session("2025-11-25", json::object());
    state.sessions.record_initialize(with, "2025-11-25", json::object(), kSampling);
    const std::string without = state.sessions.create_session("2025-11-25", json::object());
    state.sessions.record_initialize(without, "2025-11-25", json::object(), {{"elicitation", json::object()}});

    json ok = run_dispatch(call(1, "needs_sampling", json(nullptr)), state, with);
    REQUIRE(ok.contains("result"));
    REQUIRE_EQ(*runs, 1);
    json err = run_dispatch(call(2, "needs_sampling", json(nullptr)), state, without);
    REQUIRE_EQ(code_of(err), -32021);
    REQUIRE_EQ(err["error"]["data"]["requiredCapabilities"], kSampling);
    REQUIRE_EQ(*runs, 1);
    // No session at all: nothing declared.
    REQUIRE_EQ(code_of(run_dispatch(call(3, "needs_sampling", json(nullptr)), state)), -32021);
}

TEST_CASE("required capabilities: a handler can throw MissingRequiredClientCapability") {
    McpServerState state;
    add_throwing_tool(state);
    json args_call = call(5, "maybe_roots", meta());
    args_call["params"]["arguments"] = {{"use_roots", true}};
    json res = run_dispatch(args_call, state);
    REQUIRE_EQ(code_of(res), -32021);
    REQUIRE_EQ(res["id"].get<int>(), 5);
    REQUIRE_EQ(res["error"]["data"]["requiredCapabilities"], json({{"roots", json::object()}}));
    REQUIRE_EQ(res["error"]["message"].get<std::string>(),
               std::string("Server requires the roots capability for this request"));

    args_call["params"]["_meta"] = meta({{"roots", json::object()}});
    REQUIRE(run_dispatch(args_call, state).contains("result"));
    args_call["params"]["arguments"] = {{"use_roots", false}};
    args_call["params"]["_meta"] = meta();
    REQUIRE(run_dispatch(args_call, state).contains("result"));
}

// stdio and WebSocket share handle_rpc_text: errors arrive as JSON-RPC
// errors with the request's id.
TEST_CASE("required capabilities and _meta validation over the message transports (handle_rpc_text)") {
    McpServerState state;
    auto runs = std::make_shared<int>(0);
    add_sampling_tool(state, runs);
    auto out = run_rpc_text(state, call(3, "needs_sampling", meta()).dump());
    REQUIRE_EQ(out.size(), std::size_t(1));
    REQUIRE_EQ(code_of(out[0]), -32021);
    REQUIRE_EQ(out[0]["id"].get<int>(), 3);

    json m = meta();
    m.erase("io.modelcontextprotocol/clientCapabilities");
    out = run_rpc_text(state, call(4, "needs_sampling", m).dump());
    REQUIRE_EQ(out.size(), std::size_t(1));
    REQUIRE_EQ(code_of(out[0]), -32602);
    REQUIRE_EQ(out[0]["id"].get<int>(), 4);
    REQUIRE_EQ(*runs, 0);
}
#endif

// ---------------------------------------------------------------------------
// Streamable HTTP
// ---------------------------------------------------------------------------

TEST_CASE("meta validation over HTTP: malformed 2026-07-28 _meta is 400 + -32602 with the request id") {
    LoopbackServer server(asio_full_mcp::testing::make_server());

    // The suite's three cases: no _meta, _meta without protocolVersion,
    // _meta without clientCapabilities (all with the 2026-07-28 header).
    json missing_meta = rpc(101, "server/discover");
    json no_version = rpc(102, "server/discover", {{"_meta", meta()}});
    no_version["params"]["_meta"].erase("io.modelcontextprotocol/protocolVersion");
    json no_caps = rpc(104, "server/discover", {{"_meta", meta()}});
    no_caps["params"]["_meta"].erase("io.modelcontextprotocol/clientCapabilities");
    json bad_caps = rpc(105, "tools/list", {{"_meta", meta()}});
    bad_caps["params"]["_meta"]["io.modelcontextprotocol/clientCapabilities"] = json::array();
    json no_params = {{"jsonrpc", "2.0"}, {"id", 106}, {"method", "tools/list"}};
    for (json body : {missing_meta, no_version, no_caps, bad_caps, no_params}) {
        auto res = post(server, body, modern_headers(body));
        REQUIRE_EQ(res.result(), http::status::bad_request);
        json b = json::parse(res.body());
        REQUIRE_EQ(code_of(b), -32602);
        REQUIRE_EQ(b["id"], body["id"]);
        REQUIRE_EQ(header(res, "Mcp-Session-Id"), std::string(""));
    }

    // clientInfo omitted: served (200).
    json no_info = rpc(107, "server/discover", {{"_meta", meta()}});
    no_info["params"]["_meta"].erase("io.modelcontextprotocol/clientInfo");
    REQUIRE_EQ(post(server, no_info, modern_headers(no_info)).result(), http::status::ok);

    // A notification without capabilities is still accepted (202, no body).
    json note = {{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"},
                 {"params", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", kModern}}}}}};
    REQUIRE_EQ(post(server, note, modern_headers(note)).result(), http::status::accepted);

    // Unchanged: header/_meta mismatch -32020, unsupported version -32022.
    json mismatch = rpc(108, "tools/list", {{"_meta", meta()}});
    mismatch["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"] = "v999.0.0";
    auto res = post(server, mismatch, modern_headers(mismatch));
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(code_of(json::parse(res.body())), -32020);
    json list = rpc(109, "tools/list", {{"_meta", meta()}});
    auto h = modern_headers(list);
    h["MCP-Protocol-Version"] = "1900-01-01";
    res = post(server, list, h);
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(code_of(json::parse(res.body())), -32022);

    REQUIRE_EQ(server.state->sessions.active_session_count(), std::size_t(0));
}

TEST_CASE("meta validation over HTTP: a session-era client without _meta is unaffected") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    auto init = server.post_mcp(kInitialize, "");
    REQUIRE_EQ(init.result(), http::status::ok);
    const std::string session = header(init, "Mcp-Session-Id");
    REQUIRE(!session.empty());
    // No MCP-Protocol-Version header, no _meta: a session request, 200.
    const json list = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}};
    auto listed = server.post_mcp(list, "", session);
    REQUIRE_EQ(listed.result(), http::status::ok);
    REQUIRE(json::parse(listed.body())["result"]["tools"].is_array());
    // With the negotiated 2025 header and a progressToken-only _meta: 200.
    json call_body = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"},
                      {"params", {{"name", "multiply"}, {"arguments", {{"a", 2}, {"b", 3}}},
                                  {"_meta", {{"progressToken", "p"}}}}}};
    auto called = server.request(http::verb::post, "/mcp", call_body.dump(), "application/json",
                                 {{"Accept", "application/json, text/event-stream"}, {"Mcp-Session-Id", session},
                                  {"MCP-Protocol-Version", "2025-03-26"}});
    REQUIRE_EQ(called.result(), http::status::ok);
    REQUIRE(called.body().find("6") != std::string::npos);
    REQUIRE(called.body().find("\"error\"") == std::string::npos);
}

#ifndef META_RED_RUN
TEST_CASE("required capabilities over HTTP: 2026-07-28 gets 400 + -32021, sessions get 200 + -32021") {
    auto state = asio_full_mcp::testing::make_server();
    auto runs = std::make_shared<int>(0);
    add_sampling_tool(*state, runs, true);
    add_throwing_tool(*state);
    LoopbackServer server(state);

    json c = call(401, "needs_sampling", meta());
    auto res = post(server, c, modern_headers(c));
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(header(res, "Content-Type"), std::string("application/json"));
    json b = json::parse(res.body());
    REQUIRE_EQ(code_of(b), -32021);
    REQUIRE_EQ(b["id"].get<int>(), 401);
    REQUIRE_EQ(b["error"]["data"]["requiredCapabilities"], kSampling);

    // A streaming tool with a progressToken: still a plain 400, no stream.
    c["params"]["_meta"]["progressToken"] = "p1";
    res = post(server, c, modern_headers(c));
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(header(res, "Content-Type"), std::string("application/json"));
    REQUIRE_EQ(*runs, 0);

    // Declared: runs (and streams its progress).
    c["params"]["_meta"]["io.modelcontextprotocol/clientCapabilities"] = kSampling;
    res = post(server, c, modern_headers(c));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE(res.body().find("ran") != std::string::npos);
    REQUIRE_EQ(*runs, 1);

    // Thrown by the handler (plain JSON reply): 400 + -32021 as well.
    json t = call(402, "maybe_roots", meta());
    t["params"]["arguments"] = {{"use_roots", true}};
    res = post(server, t, modern_headers(t));
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(code_of(json::parse(res.body())), -32021);

    // 2025-11-25 session that did not declare sampling: the same error in a
    // 200 response, like every JSON-RPC error of a session.
    json init = kInitialize;
    init["params"]["protocolVersion"] = "2025-11-25";
    init["params"]["capabilities"] = json::object();
    auto initialized = server.post_mcp(init, "");
    const std::string session = header(initialized, "Mcp-Session-Id");
    REQUIRE(!session.empty());
    auto legacy = server.post_mcp(call(5, "needs_sampling", json(nullptr)), "", session);
    REQUIRE_EQ(legacy.result(), http::status::ok);
    REQUIRE_EQ(code_of(json::parse(legacy.body())), -32021);
    REQUIRE_EQ(*runs, 1);

    // A session that declared sampling in initialize: runs.
    init["params"]["capabilities"] = kSampling;
    const std::string sampling_session = header(server.post_mcp(init, ""), "Mcp-Session-Id");
    auto ran = server.post_mcp(call(6, "needs_sampling", json(nullptr)), "", sampling_session);
    REQUIRE_EQ(ran.result(), http::status::ok);
    REQUIRE(ran.body().find("ran") != std::string::npos);
    REQUIRE_EQ(*runs, 2);
}
#endif

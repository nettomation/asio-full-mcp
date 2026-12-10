// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "transport/http_request_metadata.hpp"

// Streamable HTTP for revision 2026-07-28 (http_mcp_endpoint.cpp,
// handle_stateless_post): every POST stands alone, without initialize and
// without Mcp-Session-Id; the request metadata headers must mirror the body
// (http_request_metadata.hpp). The session-based flow of 2025-11-25 is
// tested in test_integration_http.cpp and stays unchanged.

using namespace asio_full_mcp::testing::oauth;

namespace {

const std::string kModern = "2026-07-28";

json modern_request(int id, const std::string& method, json params = json::object()) {
    params["_meta"]["io.modelcontextprotocol/protocolVersion"] = kModern;
    params["_meta"]["io.modelcontextprotocol/clientCapabilities"] = json::object();
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

// The metadata headers a conforming 2026-07-28 client sends for `body`.
std::map<std::string, std::string> modern_headers(const json& body, const std::string& token = "") {
    std::map<std::string, std::string> h = {{"Accept", "application/json, text/event-stream"},
                                            {"MCP-Protocol-Version", kModern},
                                            {"Mcp-Method", body.value("method", "")}};
    if (body.contains("params") && body["params"].contains("name")) h["Mcp-Name"] = body["params"]["name"].get<std::string>();
    if (!token.empty()) h["Authorization"] = "Bearer " + token;
    return h;
}

http::response<http::string_body> post(LoopbackServer& server, const json& body,
                                       const std::map<std::string, std::string>& headers) {
    return server.request(http::verb::post, "/mcp", body.dump(), "application/json", headers);
}

} // namespace

TEST_CASE("StatelessHTTP: tools/list and tools/call without initialize or session") {
    LoopbackServer server(asio_full_mcp::testing::make_server());

    const json list = modern_request(1, "tools/list");
    auto res = post(server, list, modern_headers(list));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Mcp-Session-Id"), std::string(""));  // none issued
    REQUIRE_EQ(header(res, "Content-Type"), std::string("application/json"));
    json body = json::parse(res.body());
    REQUIRE(body["result"]["tools"].size() > 0);
    REQUIRE_EQ(body["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE(body["result"]["_meta"].contains("io.modelcontextprotocol/serverInfo"));

    const json call = modern_request(2, "tools/call", {{"name", "multiply"}, {"arguments", {{"a", 6}, {"b", 7}}}});
    res = post(server, call, modern_headers(call));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Mcp-Session-Id"), std::string(""));
    body = json::parse(res.body());
    REQUIRE(body["result"]["content"][0]["text"].get<std::string>().find("42") != std::string::npos);

    // An Mcp-Session-Id sent by the client is ignored, not echoed or checked.
    auto with_session = modern_headers(list);
    with_session["Mcp-Session-Id"] = "not-a-session";
    res = post(server, list, with_session);
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Mcp-Session-Id"), std::string(""));

    // No session was created by any of these.
    REQUIRE_EQ(server.state->sessions.active_session_count(), std::size_t(0));

    // server/discover works the same way.
    const json discover = modern_request(3, "server/discover");
    res = post(server, discover, modern_headers(discover));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE(res.body().find("supportedVersions") != std::string::npos);
}

TEST_CASE("StatelessHTTP: progress streams on the request's own SSE response") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    json call = modern_request(5, "tools/call", {{"name", "slow_countdown"}, {"arguments", {{"steps", 1}}}});
    call["params"]["_meta"]["progressToken"] = "p1";
    auto res = post(server, call, modern_headers(call));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Content-Type").rfind("text/event-stream", 0), std::size_t(0));
    REQUIRE_EQ(header(res, "Mcp-Session-Id"), std::string(""));
    const std::string& events = res.body();
    const auto progress = events.find("notifications/progress");
    const auto result = events.find("Finished 1 async steps");
    REQUIRE(progress != std::string::npos);
    REQUIRE(result != std::string::npos);
    REQUIRE(progress < result);
}

TEST_CASE("StatelessHTTP: version, header and method errors") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    const json list = modern_request(1, "tools/list");
    auto code_of = [](const http::response<http::string_body>& r) {
        json b = json::parse(r.body());
        return b["error"]["code"].get<int>();
    };

    // Unsupported revision in the header: 400 + UnsupportedProtocolVersionError.
    auto h = modern_headers(list);
    h["MCP-Protocol-Version"] = "1900-01-01";
    auto res = post(server, list, h);
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(code_of(res), -32022);
    json err = json::parse(res.body());
    REQUIRE_EQ(err["error"]["data"]["requested"].get<std::string>(), std::string("1900-01-01"));
    REQUIRE_EQ(err["error"]["data"]["supported"][0].get<std::string>(), kModern);

    // A 2026-07-28 header on a body without the _meta version: malformed
    // request, 400 Invalid params (test_meta_validation.cpp has the rest).
    json legacy_body = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/list"}};
    res = post(server, legacy_body, modern_headers(legacy_body));
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(code_of(res), -32602);
    // Header and body disagree, or the header is missing: 400 HeaderMismatch.
    h = modern_headers(list);
    h.erase("MCP-Protocol-Version");
    res = post(server, list, h);
    REQUIRE_EQ(res.result(), http::status::bad_request);
    REQUIRE_EQ(code_of(res), -32020);
    h = modern_headers(list);
    h["Mcp-Method"] = "tools/call";
    REQUIRE_EQ(code_of(post(server, list, h)), -32020);
    h.erase("Mcp-Method");
    REQUIRE_EQ(post(server, list, h).result(), http::status::bad_request);

    // tools/call needs Mcp-Name; the base64 form is decoded before comparing.
    const json call = modern_request(2, "tools/call", {{"name", "multiply"}, {"arguments", {{"a", 1}, {"b", 2}}}});
    h = modern_headers(call);
    h.erase("Mcp-Name");
    REQUIRE_EQ(code_of(post(server, call, h)), -32020);
    h["Mcp-Name"] = "add";
    REQUIRE_EQ(code_of(post(server, call, h)), -32020);
    h["Mcp-Name"] = "=?base64?bXVsdGlwbHk=?=";  // "multiply"
    REQUIRE_EQ(post(server, call, h).result(), http::status::ok);

    // Unknown method: 404 with a JSON-RPC body (a modern server, not a missing endpoint).
    const json unknown = modern_request(3, "no/such/method");
    res = post(server, unknown, modern_headers(unknown));
    REQUIRE_EQ(res.result(), http::status::not_found);
    REQUIRE_EQ(code_of(res), -32601);

    // A notification: 202 without a body.
    json note = {{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"},
                 {"params", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", kModern}}}}}};
    res = post(server, note, modern_headers(note));
    REQUIRE_EQ(res.result(), http::status::accepted);
    REQUIRE(res.body().empty());

    // GET (notification stream) and DELETE (end a session) don't exist in 2026-07-28.
    for (auto verb : {http::verb::get, http::verb::delete_}) {
        auto r = server.request(verb, "/mcp", "", "", {{"MCP-Protocol-Version", kModern}});
        REQUIRE_EQ(r.result(), http::status::method_not_allowed);
        REQUIRE_EQ(header(r, "Allow"), std::string("POST"));
    }
}

TEST_CASE("StatelessHTTP: the legacy session flow is unchanged next to it") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    auto init = server.post_mcp(kInitialize, "");
    REQUIRE_EQ(init.result(), http::status::ok);
    const std::string session = header(init, "Mcp-Session-Id");
    REQUIRE(!session.empty());
    const json list = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}};
    REQUIRE_EQ(server.post_mcp(list, "").result(), http::status::bad_request);  // legacy needs the session
    auto listed = server.post_mcp(list, "", session);
    REQUIRE_EQ(listed.result(), http::status::ok);
    REQUIRE_EQ(header(listed, "Mcp-Session-Id"), session);
    REQUIRE(!json::parse(listed.body())["result"].contains("resultType"));  // legacy result shape
    REQUIRE_EQ(server.request(http::verb::delete_, "/mcp", "", "", {{"Mcp-Session-Id", session}}).result(),
               http::status::no_content);
}

TEST_CASE("StatelessHTTP: request metadata validation helpers") {
    REQUIRE_EQ(*decode_header_value("plain"), std::string("plain"));
    REQUIRE_EQ(*decode_header_value("=?base64?SGVsbG8sIOS4lueVjA==?="), std::string("Hello, \xe4\xb8\x96\xe7\x95\x8c"));
    REQUIRE_EQ(*decode_header_value("=?base64?PT9iYXNlNjQ/bGl0ZXJhbD89?="), std::string("=?base64?literal?="));
    REQUIRE(!decode_header_value("=?base64?a-b_?=").has_value());
    REQUIRE(!decode_header_value("=?base64?***?=").has_value());

    REQUIRE(is_stateless_request(json::object(), "2026-07-28"));
    REQUIRE(is_stateless_request(modern_request(1, "tools/list"), ""));
    REQUIRE_FALSE(is_stateless_request(json{{"method", "tools/list"}}, "2025-11-25"));
    REQUIRE_FALSE(is_stateless_request(json{{"method", "initialize"}}, ""));

    const json read = modern_request(1, "resources/read", {{"uri", "config://server"}});
    std::map<std::string, std::string> h = {{"MCP-Protocol-Version", kModern}, {"Mcp-Method", "resources/read"},
                                            {"Mcp-Name", "config://server"}};
    auto lookup = [&h](std::string_view name) -> std::optional<std::string> {
        auto it = h.find(std::string(name));
        if (it == h.end()) return std::nullopt;
        return it->second;
    };
    REQUIRE(!validate_request_metadata(read, lookup).has_value());
    h["Mcp-Name"] = "config://other";
    auto err = validate_request_metadata(read, lookup);
    REQUIRE(err.has_value());
    json e = *err;
    REQUIRE_EQ(e["id"].get<int>(), 1);
    REQUIRE_EQ(e["error"]["code"].get<int>(), -32020);
}

// MRTR (basic/patterns/mrtr): greet_me asks with an InputRequiredResult in a
// plain JSON response (no SSE, no session); the retry is a new, independent
// POST carrying inputResponses + requestState.
TEST_CASE("StatelessHTTP: a question is an InputRequiredResult, the retry completes the call") {
    LoopbackServer server(asio_full_mcp::testing::make_server());
    json call = modern_request(1, "tools/call", {{"name", "greet_me"}, {"arguments", json::object()}});
    call["params"]["_meta"]["io.modelcontextprotocol/clientCapabilities"] = {{"elicitation", {{"form", json::object()}}}};
    auto res = post(server, call, modern_headers(call));
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(header(res, "Content-Type"), std::string("application/json"));
    REQUIRE_EQ(header(res, "Mcp-Session-Id"), std::string(""));
    json body = json::parse(res.body());
    REQUIRE_EQ(body["result"]["resultType"].get<std::string>(), std::string("input_required"));
    REQUIRE(body["result"]["_meta"].contains("io.modelcontextprotocol/serverInfo"));
    const std::string key = body["result"]["inputRequests"].begin().key();
    REQUIRE_EQ(body["result"]["inputRequests"][key]["method"].get<std::string>(), std::string("elicitation/create"));

    json retry = call;
    retry["id"] = 2;  // "The JSON-RPC id MUST be different"
    retry["params"]["inputResponses"] = {{key, {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}};
    retry["params"]["requestState"] = body["result"]["requestState"];
    res = post(server, retry, modern_headers(retry));
    REQUIRE_EQ(res.result(), http::status::ok);
    body = json::parse(res.body());
    REQUIRE_EQ(body["id"].get<int>(), 2);
    REQUIRE_EQ(body["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(body["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, Ada!"));

    retry["params"]["requestState"] = "not-a-state";
    body = json::parse(post(server, retry, modern_headers(retry)).body());
    REQUIRE_EQ(body["error"]["code"].get<int>(), -32602);
}

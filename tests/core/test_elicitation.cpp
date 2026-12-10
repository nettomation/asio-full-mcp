// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/client_requests.hpp"
#include "dispatcher.hpp"
#include "transport/http_transport.hpp"
#include "rpc_session.hpp"

#include <thread>

// MCP elicitation: the server asks the user something in the middle of a
// tool call (ToolContext::elicit), the client answers with a JSON-RPC
// response. Registry and capability rules, the shared callback, and the
// whole round trip over HTTP with the demo tool greet_me. Sampling
// (ToolContext::sample, sampling/createMessage) for 2025-11-25 sessions uses
// the same mechanism: callback mapping, stdio and HTTP round trips.

namespace {

template <typename T>
T run(net::io_context& ioc, net::awaitable<T> aw) {
    std::optional<T> out;
    net::co_spawn(ioc, std::move(aw), [&](std::exception_ptr e, T v) {
        if (e) std::rethrow_exception(e);
        out = std::move(v);
    });
    ioc.run();
    ioc.restart();
    return std::move(*out);
}

const json kNameSchema = {
    {"type", "object"},
    {"properties", {{"name", {{"type", "string"}}}}},
    {"required", json::array({"name"})}
};

// Runs ctx.elicit through make_elicit_callback; the fake client answers
// each elicitation/create it is sent with `reply(request)` (nullopt: never).
ElicitResult elicit_with(const McpServerState& state, std::function<std::optional<json>(const json&)> reply,
                         json schema = kNameSchema) {
    net::io_context ioc;
    RpcSink sink = [&](json message) -> net::awaitable<void> {
        REQUIRE_EQ(message["method"].get<std::string>(), std::string("elicitation/create"));
        REQUIRE_EQ(message["params"]["message"].get<std::string>(), std::string("Name?"));
        if (auto answer = reply(message)) {
            json response = *answer;
            response["jsonrpc"] = "2.0";
            if (!response.contains("id")) response["id"] = message["id"];
            // Delivered later, from "another request", like a second POST.
            net::post(ioc, [&state, response] { state.client_requests.deliver("session-1", response); });
        }
        co_return;
    };
    auto elicit = make_elicit_callback(state, "session-1", sink);
    return run(ioc, elicit("Name?", std::move(schema)));
}

json accept(json content) { return {{"result", {{"action", "accept"}, {"content", std::move(content)}}}}; }

const json kSampleParams = {{"messages", {{{"role", "user"}, {"content", {{"type", "text"}, {"text", "Hi?"}}}}}},
                            {"maxTokens", 10}};

// Runs a client-request callback from make_client_request_callback(); the fake client answers
// each sampling/createMessage with `reply(request)` (nullopt: never).
InputResult sample_with(const McpServerState& state, std::function<std::optional<json>(const json&)> reply) {
    net::io_context ioc;
    RpcSink sink = [&](json message) -> net::awaitable<void> {
        REQUIRE_EQ(message["method"].get<std::string>(), std::string("sampling/createMessage"));
        REQUIRE_EQ(message["params"], kSampleParams);
        if (auto answer = reply(message)) {
            json response = *answer;
            response["jsonrpc"] = "2.0";
            response["id"] = message["id"];
            net::post(ioc, [&state, response] { state.client_requests.deliver("session-1", response); });
        }
        co_return;
    };
    auto ask = make_client_request_callback(state, "session-1", sink);
    return run(ioc, ask(std::string(kSamplingMethod), kSampleParams));
}

const json kLlmAnswer = {{"role", "assistant"}, {"model", "m"}, {"content", {{"type", "text"}, {"text", "Hello"}}}};

// A tool that asks the client's LLM (ctx.sample), for the round trips.
void register_sample_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "sample_me",
        .description = "Asks the client's LLM",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            if (!ctx.can_ask(kSamplingMethod)) co_return ToolRegistry::make_text_result("no sampling");
            InputResult answer = co_await ctx.sample(kSampleParams);
            if (!answer.accepted()) co_return ToolRegistry::make_text_result("sampling " + answer.action);
            co_return ToolRegistry::make_text_result("LLM: " + answer.content["content"]["text"].get<std::string>());
        }
    });
}

const json kClientRoots = {{"roots", json::array({{{"uri", "file:///home/user/project"}, {"name", "project"}}})}};

// A tool that asks for the client's roots (ctx.list_roots) and reports what
// it may ask: "<roots action>:<root uris>,<s|-><r|->".
void register_roots_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "roots_me",
        .description = "Asks the client for its roots",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            InputResult answer = co_await ctx.list_roots();
            std::string uris;
            for (const auto& root : answer.content.value("roots", json::array())) uris += root.value("uri", "");
            co_return ToolRegistry::make_text_result(answer.action + ":" + uris + "," +
                                                     (ctx.can_ask(kSamplingMethod) ? "s" : "-") +
                                                     (ctx.can_ask(kRootsMethod) ? "r" : "-"));
        }
    });
}

} // namespace

TEST_CASE("Elicitation: which client capabilities allow form elicitation") {
    REQUIRE(client_supports_form_elicitation({{"elicitation", json::object()}}));         // 2025-06-18
    REQUIRE(client_supports_form_elicitation({{"elicitation", {{"form", json::object()}}}}));
    REQUIRE(client_supports_form_elicitation({{"elicitation", {{"form", json::object()}, {"url", json::object()}}}}));
    REQUIRE_FALSE(client_supports_form_elicitation({{"elicitation", {{"url", json::object()}}}}));
    REQUIRE_FALSE(client_supports_form_elicitation({{"sampling", json::object()}}));
    REQUIRE_FALSE(client_supports_form_elicitation({{"elicitation", true}}));
    REQUIRE_FALSE(client_supports_form_elicitation(json::object()));
    REQUIRE_FALSE(client_supports_form_elicitation(nullptr));
}

TEST_CASE("Elicitation: a response only counts from the session that was asked") {
    net::io_context ioc;
    PendingClientRequests requests;
    auto ticket = requests.open("session-1", ioc.get_executor());
    const json response = {{"jsonrpc", "2.0"}, {"id", ticket.id}, {"result", json::object()}};

    REQUIRE_FALSE(requests.deliver("session-2", response));                                  // other client
    REQUIRE_FALSE(requests.deliver("session-1", {{"id", "srv-999"}, {"result", json::object()}}));
    REQUIRE_FALSE(requests.deliver("session-1", {{"id", 1}, {"result", json::object()}}));  // not our id type
    REQUIRE_EQ(requests.size(), std::size_t(1));
    REQUIRE(requests.deliver("session-1", response));
    REQUIRE_FALSE(requests.deliver("session-1", response));                                  // only once
    REQUIRE_EQ(requests.size(), std::size_t(0));

    REQUIRE(is_rpc_response(response));
    REQUIRE_FALSE(is_rpc_response({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "ping"}}));
    REQUIRE_FALSE(is_rpc_response({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
}

TEST_CASE("Elicitation: a closed session cancels its open questions") {
    net::io_context ioc;
    PendingClientRequests requests;
    auto mine = requests.open("session-1", ioc.get_executor());
    auto other = requests.open("session-2", ioc.get_executor());
    requests.cancel_session("session-1");
    REQUIRE_EQ(requests.size(), std::size_t(1));  // only the other session's question is left

    std::optional<boost::system::error_code> got;
    mine.channel->async_receive([&](boost::system::error_code ec, json) { got = ec; });
    ioc.run();
    REQUIRE(got.has_value() && *got);  // the waiting receive ends with an error -> "cancel"
    REQUIRE(requests.deliver("session-2", {{"id", other.id}, {"result", json::object()}}));
}

TEST_CASE("Elicitation: the callback maps the client's answer") {
    McpServerState state;
    auto r = elicit_with(state, [](const json&) { return accept({{"name", "Ada"}}); });
    REQUIRE(r.accepted());
    REQUIRE_EQ(r.content["name"].get<std::string>(), std::string("Ada"));

    REQUIRE_EQ(elicit_with(state, [](const json&) {
        return json{{"result", {{"action", "decline"}}}}; }).action, std::string("decline"));
    REQUIRE_EQ(elicit_with(state, [](const json&) {
        return json{{"result", {{"action", "cancel"}}}}; }).action, std::string("cancel"));
    // An error response, an unknown action, or content that breaks the schema: cancel.
    REQUIRE_EQ(elicit_with(state, [](const json&) {
        return json{{"error", {{"code", -32601}, {"message", "no"}}}}; }).action, std::string("cancel"));
    REQUIRE_EQ(elicit_with(state, [](const json&) {
        return json{{"result", {{"action", "maybe"}}}}; }).action, std::string("cancel"));
    REQUIRE_EQ(elicit_with(state, [](const json&) { return accept({{"name", 42}}); }).action, std::string("cancel"));
    REQUIRE_EQ(elicit_with(state, [](const json&) { return accept(json::object()); }).action, std::string("cancel"));
    REQUIRE_EQ(state.client_requests.size(), std::size_t(0));  // nothing left behind

    // No callback (client or transport can't ask): "unsupported" at once.
    ToolContext ctx(1, state.shutdown);
    REQUIRE_FALSE(ctx.can_elicit());
    net::io_context ioc;
    REQUIRE_EQ(run(ioc, ctx.elicit("Name?", kNameSchema)).action, std::string("unsupported"));
}

TEST_CASE("Sampling: the callback maps the client's answer") {
    McpServerState state;
    InputResult r = sample_with(state, [](const json&) { return json{{"result", kLlmAnswer}}; });
    REQUIRE(r.accepted());
    REQUIRE_EQ(r.content, kLlmAnswer);  // the whole CreateMessageResult
    // No role or no content, an error response (user rejected): cancel.
    REQUIRE_EQ(sample_with(state, [](const json&) {
        return json{{"result", {{"model", "m"}, {"content", {{"type", "text"}, {"text", "x"}}}}}}; }).action, std::string("cancel"));
    REQUIRE_EQ(sample_with(state, [](const json&) {
        return json{{"result", {{"role", "assistant"}}}}; }).action, std::string("cancel"));
    REQUIRE_EQ(sample_with(state, [](const json&) {
        return json{{"error", {{"code", -1}, {"message", "User rejected sampling request"}}}}; }).action, std::string("cancel"));
    REQUIRE_EQ(state.client_requests.size(), std::size_t(0));

    // Shutdown ends the wait (the client never answers).
    state.shutdown.initiate_shutdown();
    REQUIRE_EQ(sample_with(state, [](const json&) { return std::nullopt; }).action, std::string("cancel"));
    REQUIRE_EQ(state.client_requests.size(), std::size_t(0));
}

TEST_CASE("Sampling/stdio: only a session that declared sampling gets sampling/createMessage") {
    auto state = asio_full_mcp::testing::make_server();
    register_sample_tool(*state);
    auto run_call = [&](json capabilities) {
        const std::string session = state->sessions.create_session("2025-11-25", json::object());
        state->sessions.record_initialize(session, "2025-11-25", json::object(), std::move(capabilities));
        net::io_context ioc;
        std::vector<json> sent;
        RpcSink sink;
        sink = [&](json message) -> net::awaitable<void> {
            sent.push_back(message);
            if (message.value("method", "") == "sampling/createMessage") {
                // The client's answer arrives as the next line of input.
                json answer = {{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", kLlmAnswer}};
                net::co_spawn(ioc, handle_rpc_text(answer.dump(), *state, sink, session, ""), net::detached);
            }
            co_return;
        };
        net::co_spawn(ioc, handle_rpc_text(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"sample_me","arguments":{}}})",
                                           *state, sink, session, ""), net::detached);
        ioc.run();
        state->sessions.terminate_session(session);
        return sent;
    };
    auto sent = run_call({{"sampling", json::object()}});
    REQUIRE_EQ(sent.size(), std::size_t(2));
    REQUIRE_EQ(sent[0]["method"].get<std::string>(), std::string("sampling/createMessage"));
    REQUIRE_EQ(sent[0]["params"], kSampleParams);
    REQUIRE_EQ(sent[1]["result"]["content"][0]["text"].get<std::string>(), std::string("LLM: Hello"));

    sent = run_call({{"elicitation", json::object()}});  // no sampling capability
    REQUIRE_EQ(sent.size(), std::size_t(1));
    REQUIRE_EQ(sent[0]["result"]["content"][0]["text"].get<std::string>(), std::string("no sampling"));
    REQUIRE_EQ(state->client_requests.size(), std::size_t(0));
}

TEST_CASE("Roots/stdio: roots/list goes only to a session that declared roots; bad answers cancel") {
    auto state = asio_full_mcp::testing::make_server();
    register_roots_tool(*state);
    // `answer` = the client's reply to roots/list (nullopt: none expected).
    auto run_call = [&](json capabilities, std::optional<json> answer) {
        const std::string session = state->sessions.create_session("2025-11-25", json::object());
        state->sessions.record_initialize(session, "2025-11-25", json::object(), std::move(capabilities));
        net::io_context ioc;
        std::vector<json> sent;
        RpcSink sink;
        sink = [&](json message) -> net::awaitable<void> {
            sent.push_back(message);
            if (message.value("method", "") == "roots/list") {
                REQUIRE(answer.has_value());
                json reply = *answer;
                reply["jsonrpc"] = "2.0";
                reply["id"] = message["id"];
                net::co_spawn(ioc, handle_rpc_text(reply.dump(), *state, sink, session, ""), net::detached);
            }
            co_return;
        };
        net::co_spawn(ioc, handle_rpc_text(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"roots_me","arguments":{}}})",
                                           *state, sink, session, ""), net::detached);
        ioc.run();
        state->sessions.terminate_session(session);
        return sent;
    };
    auto text = [](const json& m) { return m["result"]["content"][0]["text"].get<std::string>(); };

    auto sent = run_call({{"roots", {{"listChanged", true}}}}, json{{"result", kClientRoots}});
    REQUIRE_EQ(sent.size(), std::size_t(2));
    REQUIRE_EQ(sent[0]["method"].get<std::string>(), std::string("roots/list"));
    REQUIRE_EQ(sent[0]["params"], json::object());
    REQUIRE_EQ(text(sent[1]), std::string("accept:file:///home/user/project,-r"));

    // Error response or an answer without a roots array: cancel.
    sent = run_call({{"roots", json::object()}}, json{{"error", {{"code", -32603}, {"message", "no"}}}});
    REQUIRE_EQ(text(sent.back()), std::string("cancel:,-r"));
    sent = run_call({{"roots", json::object()}}, json{{"result", {{"roots", "x"}}}});
    REQUIRE_EQ(text(sent.back()), std::string("cancel:,-r"));

    // Sampling declared, roots not: no roots/list, unsupported.
    sent = run_call({{"sampling", json::object()}}, std::nullopt);
    REQUIRE_EQ(sent.size(), std::size_t(1));
    REQUIRE_EQ(text(sent[0]), std::string("unsupported:,s-"));
    sent = run_call(json::object(), std::nullopt);
    REQUIRE_EQ(text(sent[0]), std::string("unsupported:,--"));
    REQUIRE_EQ(state->client_requests.size(), std::size_t(0));
}

TEST_CASE("Elicitation: stops waiting at shutdown") {
    McpServerState state;
    state.shutdown.initiate_shutdown();
    // The client never answers; the wait ends at the first 15 s check... unless
    // shutdown is already flagged, which ends it before waiting at all.
    REQUIRE_EQ(elicit_with(state, [](const json&) { return std::nullopt; }).action, std::string("cancel"));
    REQUIRE_EQ(state.client_requests.size(), std::size_t(0));
}

// ---------------------------------------------------------------------------
// Over HTTP: tools/call answers with an event stream carrying the question;
// the answer comes as a separate POST.
// ---------------------------------------------------------------------------

namespace {

struct Server {
    std::shared_ptr<McpServerState> state = asio_full_mcp::testing::make_server();
    net::io_context ioc{1};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::thread thread;
    Server() {
        net::co_spawn(ioc, listen_loop(acceptor, *state, nullptr), net::detached);
        thread = std::thread([this] { ioc.run(); });
    }
    ~Server() {
        state->shutdown.initiate_shutdown();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }
    unsigned short port() const { return acceptor.local_endpoint().port(); }
};

// A raw HTTP/1.1 connection, so a streamed response can be read piece by piece.
struct Connection {
    net::io_context ioc;
    tcp::socket socket{ioc};
    std::string received;
    explicit Connection(unsigned short port) {
        socket.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), port});
    }
    void post(const json& body, const std::string& session_id) {
        const std::string payload = body.dump();
        std::string req = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                          "Accept: application/json, text/event-stream\r\n";
        if (!session_id.empty()) req += "Mcp-Session-Id: " + session_id + "\r\n";
        req += "Content-Length: " + std::to_string(payload.size()) + "\r\n\r\n" + payload;
        net::write(socket, net::buffer(req));
    }
    // Reads until `needle` has arrived; returns everything received so far.
    const std::string& read_until(const std::string& needle) {
        char buf[4096];
        while (received.find(needle) == std::string::npos) {
            std::size_t n = socket.read_some(net::buffer(buf));
            received.append(buf, n);
        }
        return received;
    }
};

// The JSON of the first SSE "data:" line containing `needle`.
json sse_message(const std::string& stream, const std::string& needle) {
    std::size_t at = stream.find(needle);
    REQUIRE(at != std::string::npos);
    std::size_t start = stream.rfind("data: ", at) + 6;
    return json::parse(stream.substr(start, stream.find('\n', start) - start));
}

std::string initialize(unsigned short port, json capabilities) {
    Connection c(port);
    c.post({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
            {"params", {{"protocolVersion", "2025-11-25"}, {"capabilities", std::move(capabilities)},
                        {"clientInfo", {{"name", "test"}, {"version", "1"}}}}}}, "");
    const std::string& head = c.read_until("\r\n\r\n");
    const std::string key = "Mcp-Session-Id: ";
    std::size_t at = head.find(key);
    REQUIRE(at != std::string::npos);
    return head.substr(at + key.size(), 32);
}

const json kGreet = {{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"},
                     {"params", {{"name", "greet_me"}, {"arguments", json::object()}}}};

} // namespace

TEST_CASE("Integration/HTTP elicitation: question on the event stream, answer by POST") {
    Server server;
    const std::string sid = initialize(server.port(), {{"elicitation", json::object()}});
    const std::string other = initialize(server.port(), {{"elicitation", json::object()}});

    Connection call(server.port());
    call.post(kGreet, sid);
    const std::string& stream = call.read_until("elicitation/create");
    REQUIRE(stream.find("Content-Type: text/event-stream") != std::string::npos);
    json question = sse_message(stream, "elicitation/create");
    REQUIRE_EQ(question["params"]["message"].get<std::string>(), std::string("What is your name?"));
    REQUIRE_EQ(question["params"]["requestedSchema"]["required"][0].get<std::string>(), std::string("name"));

    const json answer = {{"jsonrpc", "2.0"}, {"id", question["id"]},
                         {"result", {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}};
    // Another client's session can't answer it.
    Connection intruder(server.port());
    intruder.post({{"jsonrpc", "2.0"}, {"id", question["id"]},
                   {"result", {{"action", "accept"}, {"content", {{"name", "Mallory"}}}}}}, other);
    REQUIRE(intruder.read_until("\r\n\r\n").find("HTTP/1.1 202") == 0);

    Connection reply(server.port());
    reply.post(answer, sid);
    REQUIRE(reply.read_until("\r\n\r\n").find("HTTP/1.1 202") == 0);

    const std::string& done = call.read_until("0\r\n\r\n");
    json result = sse_message(done, "\"id\":7");
    REQUIRE_EQ(result["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, Ada!"));
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(0));
}

TEST_CASE("Integration/HTTP sampling: sampling/createMessage on the event stream, answer by POST") {
    Server server;
    register_sample_tool(*server.state);
    const std::string sid = initialize(server.port(), {{"sampling", json::object()}});
    const json call_req = {{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/call"},
                           {"params", {{"name", "sample_me"}, {"arguments", json::object()}}}};
    Connection call(server.port());
    call.post(call_req, sid);
    const std::string& stream = call.read_until("sampling/createMessage");
    REQUIRE(stream.find("Content-Type: text/event-stream") != std::string::npos);
    json question = sse_message(stream, "sampling/createMessage");
    REQUIRE_EQ(question["params"], kSampleParams);

    Connection reply(server.port());
    reply.post({{"jsonrpc", "2.0"}, {"id", question["id"]}, {"result", kLlmAnswer}}, sid);
    REQUIRE(reply.read_until("\r\n\r\n").find("HTTP/1.1 202") == 0);
    const std::string& done = call.read_until("0\r\n\r\n");
    json result = sse_message(done, "\"id\":9");
    REQUIRE_EQ(result["result"]["content"][0]["text"].get<std::string>(), std::string("LLM: Hello"));
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(0));

    // Without the capability: plain JSON, no request.
    const std::string plain = initialize(server.port(), json::object());
    Connection no(server.port());
    no.post(call_req, plain);
    const std::string& res = no.read_until("no sampling");
    REQUIRE(res.find("Content-Type: application/json") != std::string::npos);
    REQUIRE(res.find("sampling/createMessage") == std::string::npos);
}

TEST_CASE("Integration/HTTP roots: roots/list on the event stream, answer by POST") {
    Server server;
    register_roots_tool(*server.state);
    const std::string sid = initialize(server.port(), {{"roots", {{"listChanged", true}}}});
    const std::string other = initialize(server.port(), {{"roots", json::object()}});
    const json call_req = {{"jsonrpc", "2.0"}, {"id", 11}, {"method", "tools/call"},
                           {"params", {{"name", "roots_me"}, {"arguments", json::object()}}}};
    Connection call(server.port());
    call.post(call_req, sid);
    const std::string& stream = call.read_until("roots/list");
    REQUIRE(stream.find("Content-Type: text/event-stream") != std::string::npos);
    json question = sse_message(stream, "roots/list");

    // Another session can't answer it.
    Connection intruder(server.port());
    intruder.post({{"jsonrpc", "2.0"}, {"id", question["id"]},
                   {"result", {{"roots", json::array({{{"uri", "file:///evil"}}})}}}}, other);
    REQUIRE(intruder.read_until("\r\n\r\n").find("HTTP/1.1 202") == 0);

    Connection reply(server.port());
    reply.post({{"jsonrpc", "2.0"}, {"id", question["id"]}, {"result", kClientRoots}}, sid);
    REQUIRE(reply.read_until("\r\n\r\n").find("HTTP/1.1 202") == 0);
    const std::string& done = call.read_until("0\r\n\r\n");
    json result = sse_message(done, "\"id\":11");
    REQUIRE_EQ(result["result"]["content"][0]["text"].get<std::string>(),
               std::string("accept:file:///home/user/project,-r"));
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(0));

    // Without the capability: plain JSON, no request.
    const std::string plain = initialize(server.port(), {{"elicitation", json::object()}});
    Connection no(server.port());
    no.post(call_req, plain);
    const std::string& res = no.read_until("unsupported");
    REQUIRE(res.find("roots/list") == std::string::npos);
}

TEST_CASE("Integration/HTTP elicitation: clients without the capability get plain JSON and no question") {
    Server server;
    const std::string sid = initialize(server.port(), json::object());
    Connection call(server.port());
    call.post(kGreet, sid);
    const std::string& res = call.read_until("no elicitation support");
    REQUIRE(res.find("Content-Type: application/json") != std::string::npos);
    REQUIRE(res.find("elicitation/create") == std::string::npos);

    // Other tools of an elicitation-capable client still answer as plain JSON.
    const std::string sid2 = initialize(server.port(), {{"elicitation", json::object()}});
    Connection mult(server.port());
    mult.post({{"jsonrpc", "2.0"}, {"id", 8}, {"method", "tools/call"},
               {"params", {{"name", "multiply"}, {"arguments", {{"a", 6}, {"b", 7}}}}}}, sid2);
    const std::string& m = mult.read_until("42.0");
    REQUIRE(m.find("Content-Type: application/json") != std::string::npos);
}

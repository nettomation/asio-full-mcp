// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "rpc_session.hpp"
#include "subscriptions.hpp"
#include "transport/http_transport.hpp"

#include <algorithm>
#include <deque>
#include <thread>

// Mixed revisions on ONE server instance: a 2025-11-25 session client and a
// 2026-07-28 sessionless client at the same time. Each gets its own
// revision's behaviour (initialize/ping/logging/setLevel; elicitation/create
// vs InputRequiredResult for the same tool; GET stream vs
// subscriptions/listen for one list change and one resource update; log
// messages per revision), and neither receives the other's messages.
// HTTP below; stdio/WebSocket share run_message_loop() (one test at the end).

namespace {

const std::string kModern = "2026-07-28";
const std::string kLegacy = "2025-11-25";
const std::string kWatched = "test://mixed/watched";

json modern_meta(json capabilities = json::object(), std::optional<std::string> log_level = std::nullopt) {
    json m = {{"io.modelcontextprotocol/protocolVersion", kModern},
              {"io.modelcontextprotocol/clientCapabilities", std::move(capabilities)}};
    if (log_level) m["io.modelcontextprotocol/logLevel"] = *log_level;
    return m;
}

json rpc(json id, const std::string& method, json params = json::object()) {
    return {{"jsonrpc", "2.0"}, {"id", std::move(id)}, {"method", method}, {"params", std::move(params)}};
}

json tool_call(json id, const std::string& name, std::optional<json> meta = std::nullopt) {
    json params = {{"name", name}, {"arguments", json::object()}};
    if (meta) params["_meta"] = *meta;
    return rpc(std::move(id), "tools/call", std::move(params));
}

// A tool that logs one info message, for the per-revision logging check.
void add_mixed_log_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "mixed_log",
        .description = "Logs one info message",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            co_await ctx.log(LogLevel::info, "hello from mixed_log", "mixed");
            co_return ToolRegistry::make_text_result("logged");
        }
    });
}

struct Server {
    std::shared_ptr<McpServerState> state = asio_full_mcp::testing::make_server();
    net::io_context ioc{1};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::thread thread;
    Server() {
        add_mixed_log_tool(*state);
        net::co_spawn(ioc, listen_loop(acceptor, *state, nullptr), net::detached);
        thread = std::thread([this] { ioc.run(); });
    }
    ~Server() {
        state->shutdown.initiate_shutdown();
        state->notifications.close_all();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }
    unsigned short port() const { return acceptor.local_endpoint().port(); }
    bool eventually(const std::function<bool()>& cond) {
        for (int i = 0; i < 400; ++i) {
            if (cond()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return cond();
    }
};

// One raw TCP connection (a whole SSE stream can be read incrementally).
struct Connection {
    net::io_context ioc;
    tcp::socket socket{ioc};
    std::string received;
    explicit Connection(unsigned short port) { socket.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), port}); }
    // A 2025-11-25 POST (with the session id unless empty).
    void post_legacy(const json& body, const std::string& session_id) {
        std::string head = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                           "Accept: application/json, text/event-stream\r\n";
        if (!session_id.empty()) head += "Mcp-Session-Id: " + session_id + "\r\nMCP-Protocol-Version: " + kLegacy + "\r\n";
        send(head, body);
    }
    // A 2026-07-28 POST: no session, version header + Mcp-Method/Mcp-Name.
    void post_modern(const json& body) {
        std::string head = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                           "Accept: application/json, text/event-stream\r\nMCP-Protocol-Version: " + kModern +
                           "\r\nMcp-Method: " + body.value("method", "") + "\r\n";
        if (body.contains("params") && body["params"].contains("name")) {
            head += "Mcp-Name: " + body["params"]["name"].get<std::string>() + "\r\n";
        }
        send(head, body);
    }
    void get_stream(const std::string& session_id) {
        net::write(socket, net::buffer("GET /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept: text/event-stream\r\n"
                                       "Mcp-Session-Id: " + session_id + "\r\n\r\n"));
    }
    const std::string& read_until(const std::string& needle) {
        char buf[4096];
        while (received.find(needle) == std::string::npos) {
            boost::system::error_code ec;
            std::size_t n = socket.read_some(net::buffer(buf), ec);
            if (ec) break;
            received.append(buf, n);
        }
        return received;
    }
    // Reads one whole HTTP response (Content-Length or chunked).
    const std::string& read_response() {
        read_until("\r\n\r\n");
        const std::size_t body = received.find("\r\n\r\n") + 4;
        const std::string key = "Content-Length: ";
        std::size_t at = received.find(key);
        if (at != std::string::npos && at < body) {
            const std::size_t length = std::stoul(received.substr(at + key.size()));
            char buf[4096];
            while (received.size() < body + length) {
                boost::system::error_code ec;
                std::size_t n = socket.read_some(net::buffer(buf), ec);
                if (ec) break;
                received.append(buf, n);
            }
            return received;
        }
        return read_until("0\r\n\r\n");
    }
    // Reads until `needle` occurs `n` times (or the connection ends).
    void read_until_count(const std::string& needle, int n) {
        auto occurrences = [&] {
            int k = 0;
            for (std::size_t at = received.find(needle); at != std::string::npos; at = received.find(needle, at + 1)) ++k;
            return k;
        };
        char buf[4096];
        while (occurrences() < n) {
            boost::system::error_code ec;
            std::size_t got = socket.read_some(net::buffer(buf), ec);
            if (ec) break;
            received.append(buf, got);
        }
    }
private:
    void send(const std::string& head, const json& body) {
        const std::string payload = body.dump();
        net::write(socket, net::buffer(head + "Content-Length: " + std::to_string(payload.size()) + "\r\n\r\n" + payload));
    }
};

// Every SSE "data:" payload, or the JSON body of a plain response.
std::vector<json> messages_in(const std::string& raw) {
    std::vector<json> out;
    std::size_t at = 0;
    while ((at = raw.find("data: ", at)) != std::string::npos) {
        at += 6;
        out.push_back(json::parse(raw.substr(at, raw.find('\n', at) - at)));
    }
    if (out.empty()) {
        std::size_t body = raw.find("\r\n\r\n");
        if (body != std::string::npos && raw.find('{', body) != std::string::npos) {
            out.push_back(json::parse(raw.substr(raw.find('{', body))));
        }
    }
    return out;
}

std::string status_line(const std::string& raw) { return raw.substr(0, raw.find("\r\n")); }

json sub_id_of(const json& message) {
    json m = message;
    for (const char* holder : {"params", "result"}) {
        if (m.contains(holder) && m[holder].is_object() && m[holder].contains("_meta")) {
            return m[holder]["_meta"].value(mcp_subscriptions::kSubscriptionIdKey, json());
        }
    }
    return nullptr;
}

std::vector<std::string> methods_of(const std::vector<json>& messages) {
    std::vector<std::string> out;
    for (const auto& m : messages) out.push_back(m.value("method", m.contains("error") ? "<error>" : "<result>"));
    return out;
}

// The legacy client: initialize (+ notifications/initialized), session id.
std::string legacy_initialize(Server& server, json capabilities) {
    Connection c(server.port());
    c.post_legacy(rpc(1, "initialize", {{"protocolVersion", kLegacy}, {"capabilities", std::move(capabilities)},
                                        {"clientInfo", {{"name", "legacy-client"}, {"version", "1"}}}}), "");
    const std::string& head = c.read_response();
    REQUIRE(head.find("HTTP/1.1 200") == 0);
    const std::string key = "Mcp-Session-Id: ";
    std::size_t at = head.find(key);
    REQUIRE(at != std::string::npos);
    const std::string sid = head.substr(at + key.size(), 32);
    Connection n(server.port());
    n.post_legacy({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, sid);
    REQUIRE(n.read_until("\r\n\r\n").find("HTTP/1.1 202") == 0);
    return sid;
}

// One request/response round trip; the raw response (headers + body).
std::string legacy_roundtrip(Server& server, const json& body, const std::string& sid) {
    Connection c(server.port());
    c.post_legacy(body, sid);
    return c.read_response();
}
std::string modern_roundtrip(Server& server, const json& body) {
    Connection c(server.port());
    c.post_modern(body);
    return c.read_response();
}

const json kFormElicitation = {{"elicitation", {{"form", json::object()}}}};

} // namespace

TEST_CASE("Mixed revisions/HTTP: initialize, ping and logging/setLevel per revision on one server") {
    Server server;
    const std::string sid = legacy_initialize(server, kFormElicitation);

    std::string raw = legacy_roundtrip(server, rpc(2, "ping"), sid);
    REQUIRE(raw.find("HTTP/1.1 200") == 0);
    REQUIRE_EQ(messages_in(raw).at(0)["result"], json::object());
    raw = legacy_roundtrip(server, rpc(3, "logging/setLevel", {{"level", "info"}}), sid);
    REQUIRE_EQ(messages_in(raw).at(0)["result"], json::object());
    REQUIRE(server.state->sessions.log_level(sid).has_value());

    // The 2026-07-28 client on the same server: the same methods do not exist.
    for (const char* method : {"initialize", "ping", "logging/setLevel"}) {
        json params = {{"_meta", modern_meta()}, {"level", "info"}, {"protocolVersion", kModern}};
        raw = modern_roundtrip(server, rpc(9, method, params));
        REQUIRE(status_line(raw).find("404") != std::string::npos);
        REQUIRE_EQ(messages_in(raw).at(0)["error"]["code"].get<int>(), -32601);
        REQUIRE(raw.find("Mcp-Session-Id") == std::string::npos);
    }
    // ... and server/discover answers it without touching the session.
    raw = modern_roundtrip(server, rpc(10, "server/discover", {{"_meta", modern_meta()}}));
    REQUIRE(raw.find("HTTP/1.1 200") == 0);
    REQUIRE(raw.find("Mcp-Session-Id") == std::string::npos);
    REQUIRE_EQ(server.state->sessions.active_session_count(), std::size_t(1));  // only the legacy one

    // The legacy client still answers ping after the 2026 traffic.
    raw = legacy_roundtrip(server, rpc(4, "ping"), sid);
    REQUIRE_EQ(messages_in(raw).at(0)["result"], json::object());
}

TEST_CASE("Mixed revisions/HTTP: the same tool asks via elicitation/create (2025) and InputRequiredResult (2026)") {
    Server server;
    const std::string sid = legacy_initialize(server, kFormElicitation);

    // 2025-11-25: greet_me sends elicitation/create on the call's event stream.
    Connection legacy_call(server.port());
    legacy_call.post_legacy(tool_call(7, "greet_me"), sid);
    const std::string& asked = legacy_call.read_until("elicitation/create");
    REQUIRE(asked.find("Content-Type: text/event-stream") != std::string::npos);
    json question = messages_in(asked).back();
    REQUIRE_EQ(question["method"].get<std::string>(), std::string("elicitation/create"));

    // While the legacy question is open, the 2026 client calls the same tool:
    // an InputRequiredResult in its own plain response, no elicitation/create.
    std::string raw = modern_roundtrip(server, tool_call(8, "greet_me", modern_meta(kFormElicitation)));
    REQUIRE(raw.find("HTTP/1.1 200") == 0);
    REQUIRE(raw.find("Mcp-Session-Id") == std::string::npos);
    json modern = messages_in(raw).at(0);
    REQUIRE_EQ(modern["result"]["resultType"].get<std::string>(), std::string("input_required"));
    REQUIRE(modern["result"].contains("requestState"));
    const std::string key = modern["result"]["inputRequests"].begin().key();
    REQUIRE_EQ(modern["result"]["inputRequests"][key]["method"].get<std::string>(), std::string("elicitation/create"));
    REQUIRE_EQ(messages_in(raw).size(), std::size_t(1));  // no server-to-client request, only the result
    REQUIRE(raw.find("Content-Type: application/json") != std::string::npos);
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(1));  // only the legacy question is pending

    // The 2026 client cannot answer the legacy question (no session).
    raw = modern_roundtrip(server, {{"jsonrpc", "2.0"}, {"id", question["id"]},
                                    {"result", {{"action", "accept"}, {"content", {{"name", "Mallory"}}}}}});
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(1));

    // Each finishes its own way.
    Connection reply(server.port());
    reply.post_legacy({{"jsonrpc", "2.0"}, {"id", question["id"]},
                       {"result", {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}}, sid);
    REQUIRE(reply.read_until("\r\n\r\n").find("HTTP/1.1 202") == 0);
    json legacy_done = messages_in(legacy_call.read_until("0\r\n\r\n")).back();
    REQUIRE_EQ(legacy_done["id"].get<int>(), 7);
    REQUIRE_EQ(legacy_done["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, Ada!"));
    REQUIRE_FALSE(legacy_done["result"].contains("resultType"));  // 2025 results carry no 2026 fields

    json retry = tool_call(9, "greet_me", modern_meta(kFormElicitation));
    retry["params"]["inputResponses"] = {{key, {{"action", "accept"}, {"content", {{"name", "Ada"}}}}}};
    retry["params"]["requestState"] = modern["result"]["requestState"];
    json modern_done = messages_in(modern_roundtrip(server, retry)).at(0);
    REQUIRE_EQ(modern_done["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(modern_done["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, Ada!"));
    REQUIRE_EQ(server.state->client_requests.size(), std::size_t(0));
}

TEST_CASE("Mixed revisions/HTTP: one list change and one resource update reach the GET stream and the listen stream, each in its format") {
    Server server;
    const std::string sid = legacy_initialize(server, json::object());
    std::string raw = legacy_roundtrip(server, rpc(2, "resources/subscribe", {{"uri", kWatched}}), sid);
    REQUIRE_EQ(messages_in(raw).at(0)["result"], json::object());

    Connection legacy_stream(server.port());
    legacy_stream.get_stream(sid);
    legacy_stream.read_until("\r\n\r\n");
    Connection listen(server.port());
    listen.post_modern(rpc("L", "subscriptions/listen",
                           {{"_meta", modern_meta()},
                            {"notifications", {{"toolsListChanged", true}, {"resourceSubscriptions", {kWatched}}}}}));
    listen.read_until("notifications/subscriptions/acknowledged");  // SSE: stays open
    REQUIRE(server.eventually([&] {
        return server.state->notifications.subscriber_count() == 2 && server.state->notifications.listen_count() == 1;
    }));

    // Triggered once each.
    server.state->notify_tools_list_changed();
    server.state->notify_resource_updated(kWatched);
    server.state->notify_prompts_list_changed();  // only the legacy stream wants this one (it gets every list change)

    auto legacy = messages_in(legacy_stream.read_until("prompts/list_changed"));
    REQUIRE(methods_of(legacy) == std::vector<std::string>({"notifications/tools/list_changed",
                                                            "notifications/resources/updated",
                                                            "notifications/prompts/list_changed"}));
    for (const auto& m : legacy) REQUIRE(sub_id_of(m).is_null());  // untagged 2025 notifications

    auto modern = messages_in(listen.read_until("notifications/resources/updated"));
    REQUIRE(methods_of(modern) == std::vector<std::string>({"notifications/subscriptions/acknowledged",
                                                            "notifications/tools/list_changed",
                                                            "notifications/resources/updated"}));
    for (const auto& m : modern) REQUIRE_EQ(sub_id_of(m), json("L"));
    REQUIRE_EQ(modern[2]["params"]["uri"].get<std::string>(), kWatched);

    // No extras: an update for a URI nobody subscribed, then a marker list
    // change. Everything up to the marker is checked on both streams.
    server.state->notify_resource_updated("test://mixed/other");
    server.state->notify_tools_list_changed();
    auto count = [](const std::vector<json>& messages, const std::string& method) {
        int n = 0;
        for (const auto& m : messages) n += m.value("method", "") == method;
        return n;
    };
    for (int i = 0; i < 2; ++i) {
        Connection& c = i == 0 ? legacy_stream : listen;
        c.read_until_count("tools/list_changed", 2);
        std::vector<json> got = messages_in(c.received);
        REQUIRE_EQ(count(got, "notifications/tools/list_changed"), 2);
        REQUIRE_EQ(count(got, "notifications/resources/updated"), 1);
        REQUIRE(c.received.find("test://mixed/other") == std::string::npos);
        REQUIRE_EQ(count(got, "notifications/prompts/list_changed"), i == 0 ? 1 : 0);
    }
}

TEST_CASE("Mixed revisions/HTTP: a ToolHandle switch from another thread reaches both streams once per real change") {
    Server server;
    ToolHandle handle = server.state->tools.register_tool({
        .name = "switched",
        .description = "Switched off and on through its handle",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("on");
        }});
    const std::string sid = legacy_initialize(server, json::object());
    Connection legacy_stream(server.port());
    legacy_stream.get_stream(sid);
    legacy_stream.read_until("\r\n\r\n");
    Connection listen(server.port());
    listen.post_modern(rpc("L", "subscriptions/listen",
                           {{"_meta", modern_meta()}, {"notifications", {{"toolsListChanged", true}}}}));
    listen.read_until("notifications/subscriptions/acknowledged");
    REQUIRE(server.eventually([&] { return server.state->notifications.subscriber_count() == 2; }));

    // This (test) thread is not the server's io thread.
    REQUIRE(handle.disable());
    REQUIRE_FALSE(handle.disable());  // no change: no notification
    for (Connection* c : {&legacy_stream, &listen}) c->read_until("tools/list_changed");
    auto names = [&](const std::string& raw) {
        std::vector<std::string> out;
        const json listed = messages_in(raw).at(0)["result"]["tools"];  // a copy: the vector is a temporary
        for (const auto& t : listed) out.push_back(t.at("name").get<std::string>());
        REQUIRE(!out.empty());
        return out;
    };
    auto has = [](const std::vector<std::string>& v, const std::string& n) {
        return std::find(v.begin(), v.end(), n) != v.end();
    };
    REQUIRE_FALSE(has(names(legacy_roundtrip(server, rpc(3, "tools/list"), sid)), "switched"));
    REQUIRE_FALSE(has(names(modern_roundtrip(server, rpc(4, "tools/list", {{"_meta", modern_meta()}}))), "switched"));
    json refused = messages_in(legacy_roundtrip(server, tool_call(5, "switched"), sid)).at(0);
    REQUIRE_EQ(refused["error"]["code"].get<int>(), -32602);

    REQUIRE(handle.enable());  // marker: everything up to it is counted
    for (Connection* c : {&legacy_stream, &listen}) {
        c->read_until_count("tools/list_changed", 2);
        int n = 0;
        for (const auto& m : messages_in(c->received)) n += m.value("method", "") == "notifications/tools/list_changed";
        REQUIRE_EQ(n, 2);
    }
    REQUIRE(has(names(legacy_roundtrip(server, rpc(6, "tools/list"), sid)), "switched"));
}

TEST_CASE("Mixed revisions/HTTP: log messages follow each revision's rule; no cross-talk") {
    Server server;
    const std::string sid = legacy_initialize(server, json::object());

    // Neither asked for logs yet: plain JSON for both, no notifications/message.
    std::string raw = legacy_roundtrip(server, tool_call(2, "mixed_log"), sid);
    REQUIRE(raw.find("notifications/message") == std::string::npos);
    raw = modern_roundtrip(server, tool_call(3, "mixed_log", modern_meta()));
    REQUIRE(raw.find("notifications/message") == std::string::npos);

    // The legacy session sets its level: its calls log, the 2026 call
    // without logLevel still does not.
    legacy_roundtrip(server, rpc(4, "logging/setLevel", {{"level", "info"}}), sid);
    auto legacy = messages_in(legacy_roundtrip(server, tool_call(5, "mixed_log"), sid));
    REQUIRE(methods_of(legacy) == std::vector<std::string>({"notifications/message", "<result>"}));
    REQUIRE_EQ(legacy[0]["params"]["data"].get<std::string>(), std::string("hello from mixed_log"));
    raw = modern_roundtrip(server, tool_call(6, "mixed_log", modern_meta()));
    REQUIRE(raw.find("notifications/message") == std::string::npos);
    REQUIRE(raw.find("Content-Type: application/json") != std::string::npos);

    // 2026 with logLevel logs on its own stream; the legacy GET stream gets nothing.
    Connection legacy_stream(server.port());
    legacy_stream.get_stream(sid);
    legacy_stream.read_until("\r\n\r\n");
    REQUIRE(server.eventually([&] { return server.state->notifications.subscriber_count() == 1; }));
    auto modern = messages_in(modern_roundtrip(server, tool_call(7, "mixed_log", modern_meta(json::object(), "debug"))));
    REQUIRE(methods_of(modern) == std::vector<std::string>({"notifications/message", "<result>"}));
    REQUIRE_EQ(modern[1]["result"]["resultType"].get<std::string>(), std::string("complete"));
    server.state->notify_tools_list_changed();  // marker: the first thing on the GET stream must be this
    auto on_stream = messages_in(legacy_stream.read_until("list_changed"));
    REQUIRE_EQ(on_stream.size(), std::size_t(1));
    REQUIRE_EQ(on_stream[0]["method"].get<std::string>(), std::string("notifications/tools/list_changed"));
}

// ---------------------------------------------------------------------------
// stdio / WebSocket: two connections on one server state (run_message_loop)
// ---------------------------------------------------------------------------

TEST_CASE("Mixed revisions/message transports: a 2025 session and a 2026 connection side by side") {
    auto state = asio_full_mcp::testing::make_server();
    add_mixed_log_tool(*state);
    net::io_context ioc;

    struct Peer {
        std::deque<std::string> lines;
        std::vector<json> sent;
        bool done = false;
    };
    Peer legacy, modern;
    legacy.lines = {rpc(1, "initialize", {{"protocolVersion", kLegacy}, {"capabilities", json::object()},
                                          {"clientInfo", {{"name", "l"}, {"version", "1"}}}}).dump(),
                    rpc(2, "ping").dump(),
                    rpc(3, "resources/subscribe", {{"uri", kWatched}}).dump(),
                    rpc(4, "logging/setLevel", {{"level", "info"}}).dump(),
                    tool_call(5, "mixed_log").dump()};
    modern.lines = {rpc(1, "ping", {{"_meta", modern_meta()}}).dump(),
                    tool_call(2, "mixed_log", modern_meta()).dump(),
                    rpc("L", "subscriptions/listen",
                        {{"_meta", modern_meta()},
                         {"notifications", {{"toolsListChanged", true}, {"resourceSubscriptions", {kWatched}}}}}).dump()};

    // Both inputs end once both peers saw the published notifications.
    bool published = false;
    auto all_read = [&] { return legacy.lines.empty() && modern.lines.empty(); };
    auto ready = [&] {
        auto has_ack = [&] {
            for (const auto& m : modern.sent) if (m.value("method", "") == "notifications/subscriptions/acknowledged") return true;
            return false;
        };
        return legacy.sent.size() >= 5 && has_ack();
    };
    auto count = [](const std::vector<json>& sent, const std::string& method) {
        int n = 0;
        for (const auto& m : sent) n += m.value("method", "") == method;
        return n;
    };
    auto run_peer = [&](Peer& peer, const std::string& session_id) {
        RpcSink sink = make_serialized_sink(ioc.get_executor(), [&peer](std::string text) -> net::awaitable<void> {
            peer.sent.push_back(json::parse(text));
            co_return;
        });
        MessageReader read = [&]() -> net::awaitable<std::string> {
            if (!peer.lines.empty()) {
                std::string line = std::move(peer.lines.front());
                peer.lines.pop_front();
                co_return line;
            }
            net::steady_timer t(co_await net::this_coro::executor);
            for (int i = 0; i < 400; ++i) {
                if (all_read() && ready() && !published) {
                    published = true;
                    state->notify_tools_list_changed();
                    state->notify_resource_updated(kWatched);
                }
                if (published && count(legacy.sent, "notifications/resources/updated") >= 1 &&
                    count(modern.sent, "notifications/resources/updated") >= 1) break;
                t.expires_after(std::chrono::milliseconds(5));
                co_await t.async_wait(net::use_awaitable);
            }
            throw boost::system::system_error(net::error::eof);
        };
        auto scope = std::make_shared<SessionScope>(*state, session_id, nullptr);
        net::co_spawn(ioc, run_message_loop(*scope, *state, read, sink, "", "test"),
                      [scope, &peer](std::exception_ptr) mutable { scope.reset(); peer.done = true; });
    };
    run_peer(legacy, state->sessions.create_session(kLegacy, json::object()));
    run_peer(modern, state->sessions.create_session(kLegacy, json::object()));
    ioc.run();
    REQUIRE(legacy.done && modern.done);
    REQUIRE(published);

    // Legacy: initialize + ping work, log message after setLevel, untagged notifications.
    REQUIRE(legacy.sent[0]["result"].contains("protocolVersion"));
    REQUIRE_EQ(legacy.sent[1]["result"], json::object());
    REQUIRE_EQ(count(legacy.sent, "notifications/message"), 1);
    REQUIRE_EQ(count(legacy.sent, "notifications/tools/list_changed"), 1);
    REQUIRE_EQ(count(legacy.sent, "notifications/resources/updated"), 1);
    REQUIRE_EQ(count(legacy.sent, "notifications/subscriptions/acknowledged"), 0);
    for (const auto& m : legacy.sent) REQUIRE(sub_id_of(m).is_null());

    // Modern: ping is -32601, no log without logLevel, only tagged listen notifications.
    REQUIRE_EQ(modern.sent[0]["error"]["code"].get<int>(), -32601);
    REQUIRE_EQ(modern.sent[1]["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(count(modern.sent, "notifications/message"), 0);
    REQUIRE_EQ(count(modern.sent, "notifications/tools/list_changed"), 1);
    REQUIRE_EQ(count(modern.sent, "notifications/resources/updated"), 1);
    for (const auto& m : modern.sent) {
        if (m.value("method", "").rfind("notifications/", 0) == 0) REQUIRE_EQ(sub_id_of(m), json("L"));
    }
}

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "dispatcher.hpp"
#include "rpc_session.hpp"
#include "subscriptions.hpp"
#include "transport/http_transport.hpp"

#include <deque>
#include <thread>

// subscriptions/listen (MCP 2026-07-28, src/subscriptions.hpp): the filter
// and messages, the hub's filtering and listen cap, the stdio/WebSocket
// message loop (several subscriptions per connection, cancel, shutdown) and
// the HTTP stream (SSE response to the POST, client close, shutdown, cap).
// The 2025-11-25 streams: GET /mcp and stdio/WebSocket sessions after
// initialize get every list change, and resource updates only for the URIs
// their session subscribed to with resources/subscribe.

namespace {

const std::string kModern = "2026-07-28";

json listen_request(json id, json notifications, bool modern = true) {
    json params = {{"notifications", std::move(notifications)}};
    if (modern) {
        params["_meta"] = {{"io.modelcontextprotocol/protocolVersion", kModern},
                           {"io.modelcontextprotocol/clientCapabilities", json::object()}};
    }
    return {{"jsonrpc", "2.0"}, {"id", std::move(id)}, {"method", "subscriptions/listen"}, {"params", std::move(params)}};
}

// _meta.subscriptionId of a notification or result; null if absent.
json sub_id_of(const json& message) {
    const json* holder = message.contains("params") ? &message.at("params")
                         : message.contains("result") ? &message.at("result") : nullptr;
    if (!holder || !holder->is_object() || !holder->contains("_meta")) return nullptr;
    const json& meta = holder->at("_meta");
    return meta.is_object() ? meta.value(mcp_subscriptions::kSubscriptionIdKey, json()) : json();
}

std::vector<std::string> methods_of(const std::vector<json>& sent) {
    std::vector<std::string> out;
    for (const auto& m : sent) out.push_back(m.value("method", m.contains("error") ? "<error>" : "<result>"));
    return out;
}

// Runs run_message_loop() over `lines`. Once every line is read, `step(sent)`
// runs every 5 ms (it may publish notifications); input ends (EOF) when it
// returns true.
std::vector<json> run_loop(McpServerState& state, const std::string& session_id, std::deque<std::string> lines,
                           std::function<bool(const std::vector<json>&)> step) {
    net::io_context ioc;
    std::vector<json> sent;
    RpcSink sink = make_serialized_sink(ioc.get_executor(), [&sent](std::string text) -> net::awaitable<void> {
        sent.push_back(json::parse(text));
        co_return;
    });
    MessageReader read = [&]() -> net::awaitable<std::string> {
        if (!lines.empty()) {
            std::string line = std::move(lines.front());
            lines.pop_front();
            co_return line;
        }
        net::steady_timer t(co_await net::this_coro::executor);
        for (int i = 0; i < 400 && !step(sent); ++i) {
            t.expires_after(std::chrono::milliseconds(5));
            co_await t.async_wait(net::use_awaitable);
        }
        throw boost::system::system_error(net::error::eof);
    };
    auto scope = std::make_shared<SessionScope>(state, session_id, nullptr);
    net::co_spawn(ioc, run_message_loop(*scope, state, read, sink, "", "test"),
                  [&](std::exception_ptr) { scope.reset(); });
    ioc.run();
    return sent;
}

bool has(const std::vector<json>& sent, const std::string& method) {
    for (const auto& m : sent) if (m.value("method", "") == method) return true;
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// Protocol pieces and the hub
// ---------------------------------------------------------------------------

TEST_CASE("Subscriptions: parse_filter accepts the four types and rejects bad shapes") {
    auto parsed = mcp_subscriptions::parse_filter(listen_request(1, {
        {"toolsListChanged", true}, {"promptsListChanged", false},
        {"resourceSubscriptions", {"test://b", "test://a", "test://a"}}}));
    REQUIRE(std::holds_alternative<NotificationFilter>(parsed));
    const NotificationFilter f = std::get<NotificationFilter>(parsed);
    REQUIRE(f.tools_list_changed);
    REQUIRE_FALSE(f.prompts_list_changed);
    REQUIRE_FALSE(f.resources_list_changed);
    REQUIRE_EQ(f.resource_uris.size(), std::size_t(2));
    // The acknowledgment names only what is on (sorted, duplicates gone).
    const json expected_ack = {{"toolsListChanged", true}, {"resourceSubscriptions", {"test://a", "test://b"}}};
    REQUIRE_EQ(mcp_subscriptions::filter_to_json(f), expected_ack);
    REQUIRE_EQ(mcp_subscriptions::filter_to_json(NotificationFilter{}), json::object());

    const json bad[] = {
        json::object(),                                         // notifications missing
        json(5),                                                // not an object
        {{"toolsListChanged", "yes"}},                          // not a boolean
        {{"resourceSubscriptions", "test://a"}},                // not an array
        {{"resourceSubscriptions", {"test://a", 7}}},           // not a string
        {{"resourceSubscriptions", {""}}},                      // empty
        {{"resourceSubscriptions", {std::string(mcp_subscriptions::kMaxUriLength + 1, 'x')}}},
    };
    for (const auto& b : bad) {
        json req = listen_request(1, b);
        if (b.is_object() && b.empty()) req["params"].erase("notifications");
        REQUIRE(std::holds_alternative<std::string>(mcp_subscriptions::parse_filter(req)));
    }
    json many = json::array();
    for (std::size_t i = 0; i <= mcp_subscriptions::kMaxResourceSubscriptions; ++i) many.push_back("test://" + std::to_string(i));
    REQUIRE(std::holds_alternative<std::string>(
        mcp_subscriptions::parse_filter(listen_request(1, {{"resourceSubscriptions", many}}))));
}

TEST_CASE("Subscriptions: acknowledgment, tagged notification and graceful end carry the request id") {
    NotificationFilter f;
    f.prompts_list_changed = true;
    json ack = mcp_subscriptions::acknowledgment("L-1", f);
    REQUIRE_EQ(ack["method"].get<std::string>(), std::string("notifications/subscriptions/acknowledged"));
    REQUIRE_EQ(sub_id_of(ack), json("L-1"));
    REQUIRE_EQ(ack["params"]["notifications"], json({{"promptsListChanged", true}}));

    json note = mcp_subscriptions::tag_notification({{"jsonrpc", "2.0"}, {"method", "notifications/resources/updated"},
                                                     {"params", {{"uri", "test://a"}}}}, 7);
    REQUIRE_EQ(sub_id_of(note), json(7));
    REQUIRE_EQ(note["params"]["uri"].get<std::string>(), std::string("test://a"));
    REQUIRE_EQ(sub_id_of(mcp_subscriptions::tag_notification({{"method", "notifications/tools/list_changed"}}, 7)), json(7));

    json end = mcp_subscriptions::graceful_end(7, {{"name", "s"}, {"version", "1"}});
    REQUIRE_EQ(end["id"], json(7));
    REQUIRE_EQ(end["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(sub_id_of(end), json(7));
}

TEST_CASE("Subscriptions: the hub delivers only what a filter wants; legacy streams get no unsubscribed resource updates") {
    McpServerState state;
    state.wire_list_changed_notifications();
    net::io_context ioc;
    NotificationFilter watch_a;
    watch_a.resource_uris = {"test://a"};
    auto [a_id, a] = state.notifications.subscribe_listen(ioc.get_executor(), watch_a);
    auto [legacy_id, legacy] = state.notifications.subscribe(ioc.get_executor());  // list_changes()
    REQUIRE_EQ(state.notifications.listen_count(), std::size_t(1));

    state.notify_resource_updated("test://b");
    state.notify_resource_updated("test://a");
    state.notify_tools_list_changed();
    auto drain = [](const std::shared_ptr<NotificationHub::Channel>& ch) {
        std::vector<json> out;
        while (ch->try_receive([&](boost::system::error_code ec, json n) { if (!ec) out.push_back(std::move(n)); })) {}
        return out;
    };
    auto got_a = drain(a);
    REQUIRE_EQ(got_a.size(), std::size_t(1));
    REQUIRE_EQ(got_a[0]["params"]["uri"].get<std::string>(), std::string("test://a"));
    auto got_legacy = drain(legacy);
    REQUIRE_EQ(got_legacy.size(), std::size_t(1));
    REQUIRE_EQ(got_legacy[0]["method"].get<std::string>(), std::string("notifications/tools/list_changed"));

    state.notifications.unsubscribe(a_id);
    REQUIRE_EQ(state.notifications.listen_count(), std::size_t(0));

    // The listen cap counts only listen subscriptions.
    state.notifications.set_max_listen_subscriptions(1);
    auto first = state.notifications.subscribe_listen(ioc.get_executor(), watch_a);
    REQUIRE(first.second != nullptr);
    REQUIRE(state.notifications.subscribe_listen(ioc.get_executor(), watch_a).second == nullptr);

    // After close_all() (shutdown) new subscriptions come back closed.
    state.notifications.close_all();
    REQUIRE_EQ(state.notifications.subscriber_count(), std::size_t(0));
    auto late = state.notifications.subscribe(ioc.get_executor());
    REQUIRE_FALSE(late.second->is_open());
    auto late_listen = state.notifications.subscribe_listen(ioc.get_executor(), watch_a);
    REQUIRE(late_listen.second != nullptr);
    REQUIRE_FALSE(late_listen.second->is_open());
    REQUIRE_EQ(state.notifications.subscriber_count(), std::size_t(0));
    state.notifications.unsubscribe(legacy_id);
}

TEST_CASE("Subscriptions: server/discover and initialize advertise listChanged and subscribe") {
    auto state = asio_full_mcp::testing::make_server();
    net::io_context ioc;
    json discover, init;
    json discover_req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "server/discover"},
                         {"params", {{"_meta", {{"io.modelcontextprotocol/protocolVersion", kModern},
                                                {"io.modelcontextprotocol/clientCapabilities", json::object()}}}}}};
    // dispatch_mcp_request takes the request by reference: keep it alive.
    const json init_req = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "initialize"},
                           {"params", {{"protocolVersion", "2025-11-25"}}}};
    net::co_spawn(ioc, dispatch_mcp_request(discover_req, *state), [&](std::exception_ptr, json r) { discover = r; });
    net::co_spawn(ioc, dispatch_mcp_request(init_req, *state), [&](std::exception_ptr, json r) { init = r; });
    ioc.run();
    const json expected_discover = {{"tools", {{"listChanged", true}}},
                                    {"resources", {{"listChanged", true}, {"subscribe", true}}},
                                    {"prompts", {{"listChanged", true}}},
                                    {"logging", json::object()}};
    REQUIRE_EQ(discover["result"]["capabilities"], expected_discover);
    REQUIRE_EQ(init["result"]["capabilities"], expected_discover);  // resources/subscribe (2025-11-25)
}

// ---------------------------------------------------------------------------
// 2025-11-25: resources/subscribe and resources/unsubscribe
// ---------------------------------------------------------------------------

namespace {

json dispatch_sync(const McpServerState& state, const json& req, const std::string& session) {
    net::io_context ioc;
    json out;
    net::co_spawn(ioc, dispatch_mcp_request(req, state, nullptr, session),
                  [&](std::exception_ptr e, json r) { if (e) std::rethrow_exception(e); out = std::move(r); });
    ioc.run();
    return out;
}

json resource_request(const std::string& method, json params) {
    return {{"jsonrpc", "2.0"}, {"id", 3}, {"method", method}, {"params", std::move(params)}};
}

int error_code_of(const json& response) {
    json r = response;
    return r.contains("error") ? r["error"]["code"].get<int>() : 0;
}

std::vector<json> drain(const std::shared_ptr<NotificationHub::Channel>& ch) {
    std::vector<json> out;
    while (ch->try_receive([&](boost::system::error_code ec, json n) { if (!ec) out.push_back(std::move(n)); })) {}
    return out;
}

} // namespace

TEST_CASE("Subscriptions/2025: resources/subscribe and unsubscribe keep the session's URIs") {
    auto state = asio_full_mcp::testing::make_server();
    const std::string session = state->sessions.create_session("2025-11-25", json::object());
    const json sub_a = resource_request("resources/subscribe", {{"uri", "test://a"}});
    json r = dispatch_sync(*state, sub_a, session);
    REQUIRE_EQ(r["result"], json::object());
    REQUIRE(state->sessions.resource_subscribed(session, "test://a"));
    REQUIRE_FALSE(state->sessions.resource_subscribed(session, "test://b"));

    // Bad uri: -32602. No session (or an unknown one): -32600.
    for (const json& params : {json::object(), json{{"uri", 5}}, json{{"uri", ""}},
                               json{{"uri", std::string(mcp_subscriptions::kMaxUriLength + 1, 'x')}}}) {
        const json bad = resource_request("resources/subscribe", params);
        REQUIRE_EQ(error_code_of(dispatch_sync(*state, bad, session)), -32602);
    }
    REQUIRE_EQ(error_code_of(dispatch_sync(*state, sub_a, "")), -32600);
    REQUIRE_EQ(error_code_of(dispatch_sync(*state, sub_a, "no-such-session")), -32600);

    // At most kMaxResourceSubscriptions per session; subscribing one again counts once.
    for (std::size_t i = 1; i < mcp_subscriptions::kMaxResourceSubscriptions; ++i) {
        const json sub = resource_request("resources/subscribe", {{"uri", "test://n" + std::to_string(i)}});
        REQUIRE_EQ(error_code_of(dispatch_sync(*state, sub, session)), 0);
    }
    const json one_more = resource_request("resources/subscribe", {{"uri", "test://too-many"}});
    REQUIRE_EQ(error_code_of(dispatch_sync(*state, one_more, session)), -32602);
    REQUIRE_EQ(error_code_of(dispatch_sync(*state, sub_a, session)), 0);

    const json unsub_a = resource_request("resources/unsubscribe", {{"uri", "test://a"}});
    REQUIRE_EQ(dispatch_sync(*state, unsub_a, session)["result"], json::object());
    REQUIRE_FALSE(state->sessions.resource_subscribed(session, "test://a"));
    REQUIRE_EQ(dispatch_sync(*state, unsub_a, session)["result"], json::object());  // again: still {}

    // 2026-07-28 has subscriptions/listen instead: Method not found.
    json modern = sub_a;
    modern["params"]["_meta"] = {{"io.modelcontextprotocol/protocolVersion", kModern},
                                 {"io.modelcontextprotocol/clientCapabilities", json::object()}};
    REQUIRE_EQ(error_code_of(dispatch_sync(*state, modern, "")), -32601);
}

TEST_CASE("Subscriptions/2025: only the subscribed session's stream gets resources/updated") {
    auto state = asio_full_mcp::testing::make_server();
    net::io_context ioc;
    const std::string s1 = state->sessions.create_session("2025-11-25", json::object());
    const std::string s2 = state->sessions.create_session("2025-11-25", json::object());
    SessionScope one(*state, "", nullptr), two(*state, "", nullptr), none(*state, "", nullptr);
    auto ch1 = one.subscribe_notifications(ioc.get_executor(), s1);
    auto ch2 = two.subscribe_notifications(ioc.get_executor(), s2);
    auto ch_none = none.subscribe_notifications(ioc.get_executor());
    REQUIRE(state->sessions.subscribe_resource(s1, "test://a", 256) == ResourceSubscribeResult::subscribed);

    state->notify_resource_updated("test://b");
    state->notify_resource_updated("test://a");
    auto got = drain(ch1);
    REQUIRE_EQ(got.size(), std::size_t(1));
    REQUIRE_EQ(got[0], json({{"jsonrpc", "2.0"}, {"method", "notifications/resources/updated"},
                             {"params", {{"uri", "test://a"}}}}));
    REQUIRE(drain(ch2).empty());
    REQUIRE(drain(ch_none).empty());

    // Unsubscribed, or the session is gone: nothing more.
    state->sessions.unsubscribe_resource(s1, "test://a");
    state->notify_resource_updated("test://a");
    REQUIRE(drain(ch1).empty());
    state->sessions.subscribe_resource(s1, "test://a", 256);
    state->sessions.terminate_session(s1);
    state->notify_resource_updated("test://a");
    REQUIRE(drain(ch1).empty());
}

// ---------------------------------------------------------------------------
// stdio / WebSocket (run_message_loop)
// ---------------------------------------------------------------------------

TEST_CASE("Subscriptions/stdio: ack first, only requested types, each tagged with its own subscription") {
    auto state = asio_full_mcp::testing::make_server();
    const std::string session = state->sessions.create_session("2025-11-25", json::object());
    int phase = 0;
    auto sent = run_loop(*state, session, {
        listen_request("tools", {{"toolsListChanged", true}}).dump(),
        listen_request(2, {{"resourceSubscriptions", {"test://watched"}}}).dump()},
        [&](const std::vector<json>& s) {
            if (phase == 0 && std::count_if(s.begin(), s.end(), [](const json& m) {
                    return m.value("method", "") == "notifications/subscriptions/acknowledged"; }) == 2) {
                state->notify_prompts_list_changed();     // nobody asked
                state->notify_resource_updated("test://other");
                state->notify_resource_updated("test://watched");
                state->notify_tools_list_changed();
                phase = 1;
                return false;
            }
            return phase == 1 && has(s, "notifications/tools/list_changed") && has(s, "notifications/resources/updated");
        });
    // Two acks, then exactly the two wanted notifications, each on its own
    // subscription; no unsolicited list change (this session never sent
    // initialize), and no response (the input ended, not the server).
    REQUIRE_EQ(sent.size(), std::size_t(4));
    for (const auto& m : sent) {
        json msg = m;
        const std::string method = msg.value("method", "");
        if (method == "notifications/tools/list_changed") REQUIRE_EQ(sub_id_of(msg), json("tools"));
        else if (method == "notifications/resources/updated") {
            REQUIRE_EQ(sub_id_of(msg), json(2));
            REQUIRE_EQ(msg["params"]["uri"].get<std::string>(), std::string("test://watched"));
        } else {
            REQUIRE_EQ(method, std::string("notifications/subscriptions/acknowledged"));
        }
    }
    REQUIRE_EQ(state->notifications.listen_count(), std::size_t(0));
    REQUIRE_EQ(state->notifications.subscriber_count(), std::size_t(0));
}

TEST_CASE("Subscriptions/stdio: notifications/cancelled, errors, and the graceful end at shutdown") {
    auto state = asio_full_mcp::testing::make_server();
    const std::string session = state->sessions.create_session("2025-11-25", json::object());
    int phase = 0;
    auto sent = run_loop(*state, session, {
        listen_request(1, {{"toolsListChanged", true}}).dump(),
        listen_request(2, {{"toolsListChanged", true}}).dump(),
        listen_request(2, {{"toolsListChanged", true}}).dump(),          // id in use
        listen_request(3, {{"toolsListChanged", "yes"}}).dump(),          // invalid filter
        listen_request(4, {{"toolsListChanged", true}}, false).dump(),    // legacy request
        R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":1}})"},
        [&](const std::vector<json>& s) {
            if (phase == 0 && state->notifications.listen_count() == 1 && s.size() >= 5) {
                state->notify_tools_list_changed();  // only subscription 2 is left
                phase = 1;
                return false;
            }
            if (phase == 1 && has(s, "notifications/tools/list_changed")) {
                state->shutdown.initiate_shutdown();
                state->notifications.close_all();
                phase = 2;
                return false;
            }
            return phase == 2 && s.back().contains("result");
        });
    std::map<int, json> errors;
    json end;
    int list_changes = 0;
    for (const auto& m : sent) {
        json msg = m;
        if (msg.contains("error")) errors[msg["id"].get<int>()] = msg["error"];
        if (msg.contains("result")) end = msg;
        if (msg.value("method", "") == "notifications/tools/list_changed") {
            ++list_changes;
            REQUIRE_EQ(sub_id_of(msg), json(2));
        }
    }
    REQUIRE_EQ(list_changes, 1);
    REQUIRE_EQ(errors.size(), std::size_t(3));
    REQUIRE_EQ(errors[2]["code"].get<int>(), -32600);
    REQUIRE_EQ(errors[3]["code"].get<int>(), -32602);
    REQUIRE_EQ(errors[4]["code"].get<int>(), -32601);
    // Only the subscription still open at shutdown gets the graceful end.
    REQUIRE_EQ(end["id"], json(2));
    REQUIRE_EQ(end["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(sub_id_of(end), json(2));
}

TEST_CASE("Subscriptions/stdio 2025: resources/subscribe brings resources/updated on the connection") {
    auto state = asio_full_mcp::testing::make_server();
    const std::string session = state->sessions.create_session("2025-11-25", json::object());
    bool published = false;
    auto sent = run_loop(*state, session, {
        R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})",
        R"({"jsonrpc":"2.0","id":1,"method":"resources/subscribe","params":{"uri":"test://a"}})"},
        [&](const std::vector<json>& s) {
            if (!published && s.size() == 2) {
                state->notify_resource_updated("test://b");
                state->notify_resource_updated("test://a");
                state->notify_tools_list_changed();
                published = true;
                return false;
            }
            return has(s, "notifications/tools/list_changed");
        });
    REQUIRE(methods_of(sent) == std::vector<std::string>({"<result>", "<result>", "notifications/resources/updated",
                                                          "notifications/tools/list_changed"}));
    REQUIRE_EQ(sent[2]["params"], json({{"uri", "test://a"}}));  // untagged, no _meta
}

TEST_CASE("Subscriptions/stdio: a session that sent initialize still gets every list change, untagged") {
    auto state = asio_full_mcp::testing::make_server();
    const std::string session = state->sessions.create_session("2025-11-25", json::object());
    bool published = false;
    auto sent = run_loop(*state, session, {
        R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})"},
        [&](const std::vector<json>& s) {
            if (!published && s.size() == 1) {
                state->notify_prompts_list_changed();
                state->notify_resource_updated("test://a");  // not subscribed: not sent
                state->notify_tools_list_changed();
                published = true;
                return false;
            }
            return has(s, "notifications/tools/list_changed");
        });
    REQUIRE(methods_of(sent) == std::vector<std::string>({"<result>", "notifications/prompts/list_changed",
                                                          "notifications/tools/list_changed"}));
    json first = sent[1];
    REQUIRE_FALSE(first.contains("params"));  // exactly as before: {"jsonrpc","method"}
}

// ---------------------------------------------------------------------------
// HTTP: the SSE response to the POST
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
        state->notifications.close_all();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }
    unsigned short port() const { return acceptor.local_endpoint().port(); }
    // Waits (up to 2 s) until `cond` holds.
    bool eventually(const std::function<bool()>& cond) {
        for (int i = 0; i < 400; ++i) {
            if (cond()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return cond();
    }
};

struct Connection {
    net::io_context ioc;
    tcp::socket socket{ioc};
    std::string received;
    explicit Connection(unsigned short port) { socket.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), port}); }
    void post_modern(const json& body) {
        const std::string payload = body.dump();
        const std::string req = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                                "Accept: application/json, text/event-stream\r\nMCP-Protocol-Version: " + kModern +
                                "\r\nMcp-Method: " + body.value("method", "") +
                                "\r\nContent-Length: " + std::to_string(payload.size()) + "\r\n\r\n" + payload;
        net::write(socket, net::buffer(req));
    }
    void get_stream(const std::string& session_id = "") {
        std::string req = "GET /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept: text/event-stream\r\n";
        if (!session_id.empty()) req += "Mcp-Session-Id: " + session_id + "\r\n";
        net::write(socket, net::buffer(req + "\r\n"));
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
};

std::vector<json> sse_messages(const std::string& stream) {
    std::vector<json> out;
    std::size_t at = 0;
    while ((at = stream.find("data: ", at)) != std::string::npos) {
        at += 6;
        out.push_back(json::parse(stream.substr(at, stream.find('\n', at) - at)));
    }
    return out;
}

} // namespace

TEST_CASE("Subscriptions/HTTP: listen answers with an SSE stream: ack, wanted notifications, tagged") {
    Server server;
    Connection c(server.port());
    c.post_modern(listen_request("L", {{"resourcesListChanged", true}, {"resourceSubscriptions", {"test://watched"}}}));
    const std::string& head = c.read_until("notifications/subscriptions/acknowledged");
    REQUIRE(head.find("HTTP/1.1 200") == 0);
    REQUIRE(head.find("Content-Type: text/event-stream") != std::string::npos);
    REQUIRE(head.find("Mcp-Session-Id") == std::string::npos);
    REQUIRE_EQ(server.state->sessions.active_session_count(), std::size_t(0));
    REQUIRE(server.eventually([&] { return server.state->notifications.listen_count() == 1; }));

    server.state->notify_tools_list_changed();           // not requested
    server.state->notify_resource_updated("test://other");
    server.state->notify_resource_updated("test://watched");
    server.state->notify_resources_list_changed();
    const std::string& stream = c.read_until("notifications/resources/list_changed");
    auto messages = sse_messages(stream);
    REQUIRE(methods_of(messages) == std::vector<std::string>({"notifications/subscriptions/acknowledged",
                                                              "notifications/resources/updated",
                                                              "notifications/resources/list_changed"}));
    for (const auto& m : messages) REQUIRE_EQ(sub_id_of(m), json("L"));
    const json expected_ack = {{"resourcesListChanged", true}, {"resourceSubscriptions", {"test://watched"}}};
    REQUIRE_EQ(messages[0]["params"]["notifications"], expected_ack);
    REQUIRE_EQ(messages[1]["params"]["uri"].get<std::string>(), std::string("test://watched"));

    // The client closing the stream ends the subscription (no response).
    boost::system::error_code ec;
    c.socket.close(ec);
    REQUIRE(server.eventually([&] { return server.state->notifications.listen_count() == 0; }));
    REQUIRE_EQ(server.state->notifications.subscriber_count(), std::size_t(0));
}

TEST_CASE("Subscriptions/HTTP: shutdown ends the stream with the graceful-end response") {
    Server server;
    Connection c(server.port());
    c.post_modern(listen_request(9, {{"toolsListChanged", true}}));
    c.read_until("notifications/subscriptions/acknowledged");
    server.state->shutdown.initiate_shutdown();
    server.state->notifications.close_all();
    const std::string& stream = c.read_until("0\r\n\r\n");
    auto messages = sse_messages(stream);
    REQUIRE_EQ(messages.size(), std::size_t(2));
    REQUIRE_EQ(messages[1]["id"], json(9));
    REQUIRE_EQ(messages[1]["result"]["resultType"].get<std::string>(), std::string("complete"));
    REQUIRE_EQ(sub_id_of(messages[1]), json(9));
    REQUIRE(messages[1]["result"]["_meta"].contains("io.modelcontextprotocol/serverInfo"));
}

TEST_CASE("Subscriptions/HTTP: invalid filter, legacy request, server-wide cap") {
    Server server;
    {
        Connection c(server.port());
        c.post_modern(listen_request(1, {{"toolsListChanged", 1}}));
        // The error body ends with "jsonrpc":"2.0"} (keys are sorted), not
        // "}}": wait for the code itself, or this waits for the idle timeout.
        const std::string& res = c.read_until("-32602");
        REQUIRE(res.find("HTTP/1.1 200") == 0);
        REQUIRE(res.find("-32602") != std::string::npos);
    }
    {
        // A session-based (2025-11-25) client has no subscriptions/listen.
        Connection c(server.port());
        const std::string init = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})";
        net::write(c.socket, net::buffer("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                                         "Accept: application/json, text/event-stream\r\nContent-Length: " +
                                         std::to_string(init.size()) + "\r\n\r\n" + init));
        const std::string& head = c.read_until("}}}");
        const std::string key = "Mcp-Session-Id: ";
        const std::string sid = head.substr(head.find(key) + key.size(), 32);
        Connection l(server.port());
        const std::string body = listen_request(2, {{"toolsListChanged", true}}, false).dump();
        net::write(l.socket, net::buffer("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                                         "Accept: application/json, text/event-stream\r\nMcp-Session-Id: " + sid +
                                         "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body));
        REQUIRE(l.read_until("-32601").find("-32601") != std::string::npos);
    }
    server.state->notifications.set_max_listen_subscriptions(1);
    Connection first(server.port());
    first.post_modern(listen_request(1, {{"toolsListChanged", true}}));
    first.read_until("notifications/subscriptions/acknowledged");
    Connection second(server.port());
    second.post_modern(listen_request(2, {{"toolsListChanged", true}}));
    const std::string& busy = second.read_until("\"jsonrpc\"");
    REQUIRE(busy.find("HTTP/1.1 503") == 0);
    REQUIRE(busy.find("Retry-After: 60") != std::string::npos);
    REQUIRE(busy.find("\"id\":2") != std::string::npos);
}

TEST_CASE("Subscriptions/HTTP: the 2025-11-25 GET stream with a session carries its resource updates") {
    Server server;
    const std::string session = server.state->sessions.create_session("2025-11-25", json::object());
    server.state->sessions.subscribe_resource(session, "test://a", 256);
    Connection c(server.port());
    c.get_stream(session);
    c.read_until("\r\n\r\n");
    REQUIRE(server.eventually([&] { return server.state->notifications.subscriber_count() == 1; }));
    server.state->notify_resource_updated("test://b");
    server.state->notify_resource_updated("test://a");
    server.state->notify_tools_list_changed();
    auto messages = sse_messages(c.read_until("list_changed"));
    REQUIRE_EQ(messages.size(), std::size_t(2));
    REQUIRE_EQ(messages[0], json({{"jsonrpc", "2.0"}, {"method", "notifications/resources/updated"},
                                  {"params", {{"uri", "test://a"}}}}));
    REQUIRE_EQ(messages[1], json({{"jsonrpc", "2.0"}, {"method", "notifications/tools/list_changed"}}));
}

TEST_CASE("Subscriptions/HTTP: the 2025-11-25 GET stream without a session: list changes, no resource updates") {
    Server server;
    Connection c(server.port());
    c.get_stream();
    c.read_until("\r\n\r\n");
    REQUIRE(server.eventually([&] { return server.state->notifications.subscriber_count() == 1; }));
    server.state->notify_resource_updated("test://a");
    server.state->notify_tools_list_changed();
    const std::string& stream = c.read_until("list_changed");
    auto messages = sse_messages(stream);
    REQUIRE_EQ(messages.size(), std::size_t(1));
    REQUIRE_EQ(messages[0], json({{"jsonrpc", "2.0"}, {"method", "notifications/tools/list_changed"}}));
}

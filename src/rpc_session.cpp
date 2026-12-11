// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "rpc_session.hpp"
#include "dispatcher.hpp"
#include "subscriptions.hpp"
#include "input_required.hpp"  // mcp_mrtr::to_input_result()

#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/beast/websocket.hpp>
#include <mutex>

namespace {

// A one-slot channel: as a lock (holding = the slot is full) and as a
// one-shot signal (send once, receive once). Thread-safe.
using Slot = net::experimental::concurrent_channel<void(boost::system::error_code)>;

// Handlers still running for one session. Starts at 1 (the read loop's own
// share); whoever drops the count to 0 signals `drained`, so the loop waits
// for the last handler without polling. Handlers release at their normal
// end, not from a destructor: a frame destroyed while suspended (io_context
// torn down) must not signal through the dead executor.
struct InFlight {
    explicit InFlight(net::any_io_executor executor) : drained(executor, 1) {}
    std::atomic<int> count{1};
    Slot drained;
    void add() { count.fetch_add(1, std::memory_order_relaxed); }
    // True if this was the last share.
    bool release() {
        if (count.fetch_sub(1, std::memory_order_acq_rel) != 1) return false;
        drained.try_send(boost::system::error_code{});
        return true;
    }
};

} // namespace

RpcSink make_serialized_sink(net::any_io_executor executor,
                             std::function<net::awaitable<void>(std::string)> write_text) {
    auto lock = std::make_shared<Slot>(executor, 1);
    return [lock, write_text = std::move(write_text)](json payload) -> net::awaitable<void> {
        std::string text = payload.dump();
        co_await lock->async_send(boost::system::error_code{}, net::use_awaitable);  // waits while held
        // Unlocked on both ends of the write, not from a destructor (see InFlight).
        auto unlock = [&lock] { lock->try_receive([](boost::system::error_code) {}); };  // next writer goes
        try {
            co_await write_text(std::move(text));
        } catch (...) {
            unlock();
            throw;
        }
        unlock();
    };
}

std::string bearer_token_from(const http::request<http::string_body>& req) {
    auto it = req.find(http::field::authorization);
    if (it == req.end()) return "";
    std::string_view value = it->value();
    constexpr std::string_view kPrefix = "Bearer ";
    if (value.size() > kPrefix.size() && value.substr(0, kPrefix.size()) == kPrefix) {
        return std::string(value.substr(kPrefix.size()));
    }
    return "";
}

bool is_benign_disconnect(const boost::system::error_code& ec) {
    return ec == net::error::eof || ec == net::error::operation_aborted ||
           ec == net::error::connection_reset || ec == net::error::broken_pipe ||
           ec == http::error::end_of_stream || ec == beast::websocket::error::closed ||
           ec == beast::error::timeout || ec == ssl::error::stream_truncated;
}

bool session_can_elicit(const McpServerState& state, const std::string& session_id) {
    return !session_id.empty() && client_supports_form_elicitation(state.sessions.client_capabilities(session_id));
}

bool session_can_request(const McpServerState& state, const std::string& session_id) {
    if (session_id.empty()) return false;
    const json capabilities = state.sessions.client_capabilities(session_id);
    return client_supports_input(kSamplingMethod, capabilities) || client_supports_input(kRootsMethod, capabilities);
}

json make_progress_notification(const json& progress_token, double progress,
                                double total, std::string message) {
    return {
        {"jsonrpc", "2.0"},
        {"method", "notifications/progress"},
        {"params", {
            {"progressToken", progress_token},
            {"progress", progress},
            {"total", total},
            {"message", std::move(message)}
        }}
    };
}

std::optional<json> progress_token_of(const json& rpc_req) {
    if (!rpc_req.is_object()) return std::nullopt;
    auto params = rpc_req.find("params");
    if (params == rpc_req.end() || !params->is_object()) return std::nullopt;
    auto meta = params->find("_meta");
    if (meta == params->end() || !meta->is_object()) return std::nullopt;
    auto token = meta->find("progressToken");
    if (token == meta->end()) return std::nullopt;
    // "MUST be a string or integer value" (number_integer or number_unsigned
    // in nlohmann::json; a float like 1.5 is not a token).
    if (!token->is_string() && !token->is_number_integer()) return std::nullopt;
    return *token;
}

ToolContext::ProgressCallback make_progress_callback(const json& rpc_req, RpcSink sink) {
    std::optional<json> token = progress_token_of(rpc_req);
    if (!token) return nullptr;
    // The last value sent, so a value that does not increase is dropped.
    struct Last {
        std::mutex mutex;
        std::optional<double> value;
    };
    return [token = std::move(*token), sink = std::move(sink), last = std::make_shared<Last>()](
               double progress, double total, std::string message) -> net::awaitable<void> {
        {
            std::lock_guard<std::mutex> lock(last->mutex);
            if (last->value && !(progress > *last->value)) co_return;
            last->value = progress;
        }
        co_await sink(make_progress_notification(token, progress, total, std::move(message)));
    };
}

json make_log_notification(LogLevel level, json data, const std::string& logger) {
    json params = {{"level", log_level_name(level)}};
    if (!logger.empty()) params["logger"] = logger;
    params["data"] = std::move(data);
    return {{"jsonrpc", "2.0"}, {"method", "notifications/message"}, {"params", std::move(params)}};
}

ToolContext::LogCallback make_log_callback(RpcSink sink) {
    return [sink = std::move(sink)](LogLevel level, json data, std::string logger) -> net::awaitable<void> {
        co_await sink(make_log_notification(level, std::move(data), logger));
    };
}

// The client's response message, or nullopt on timeout or shutdown.
static net::awaitable<std::optional<json>> await_client_response(
    const McpServerState& state, const PendingClientRequests::Ticket& ticket,
    const std::function<net::awaitable<void>()>& keepalive) {
    using namespace net::experimental::awaitable_operators;
    auto executor = co_await net::this_coro::executor;
    const auto deadline = std::chrono::steady_clock::now() + kElicitationTimeout;
    for (;;) {
        const auto left = deadline - std::chrono::steady_clock::now();
        if (left <= std::chrono::steady_clock::duration::zero() || state.shutdown.is_shutting_down()) {
            co_return std::nullopt;
        }
        net::steady_timer slice(executor, std::min<std::chrono::steady_clock::duration>(left, sse_keepalive_interval()));
        auto first = co_await (ticket.channel->async_receive(net::as_tuple(net::use_awaitable)) ||
                               slice.async_wait(net::as_tuple(net::use_awaitable)));
        if (first.index() == 0) {
            auto [ec, message] = std::get<0>(first);
            if (ec) co_return std::nullopt;
            co_return message;
        }
        if (keepalive) co_await keepalive();
    }
}

// Sends `method` with `params` to the client of `session_id` through `sink`
// (tagged with an id from state.client_requests) and waits for its response
// (await_client_response()). The answer is mapped like a 2026-07-28 input
// response of the same method (mcp_mrtr::to_input_result(): elicitation
// checked against the schema, sampling needs role + content, roots/list a
// "roots" array); an error
// response, timeout or shutdown give "cancel".
static net::awaitable<InputResult> ask_client(const McpServerState& state, std::string session_id,
                                              RpcSink sink, std::function<net::awaitable<void>()> keepalive,
                                              std::string method, json params) {
    auto ticket = state.client_requests.open(session_id, co_await net::this_coro::executor);
    struct Closer {  // the request is forgotten however this ends
        const PendingClientRequests& requests;
        std::string id;
        ~Closer() { requests.close(id); }
    } closer{state.client_requests, ticket.id};

    co_await sink(json{{"jsonrpc", "2.0"}, {"id", ticket.id}, {"method", method}, {"params", params}});
    auto response = co_await await_client_response(state, ticket, keepalive);
    if (!response) co_return InputResult{"cancel"};
    auto result = response->find("result");
    if (result == response->end() || !result->is_object()) co_return InputResult{"cancel"};
    co_return mcp_mrtr::to_input_result(method, *result, params);
}

ToolContext::ElicitCallback make_elicit_callback(const McpServerState& state, std::string session_id,
                                                 RpcSink sink, std::function<net::awaitable<void>()> keepalive) {
    return [&state, session_id = std::move(session_id), sink = std::move(sink),
            keepalive = std::move(keepalive)](std::string message, json schema) -> net::awaitable<ElicitResult> {
        co_return co_await ask_client(state, session_id, sink, keepalive, std::string(kElicitationMethod),
                                      json{{"message", std::move(message)}, {"requestedSchema", std::move(schema)}});
    };
}

ToolContext::ClientRequestCallback make_client_request_callback(const McpServerState& state, std::string session_id,
                                                               RpcSink sink,
                                                               std::function<net::awaitable<void>()> keepalive) {
    return [&state, session_id = std::move(session_id), sink = std::move(sink),
            keepalive = std::move(keepalive)](std::string method, json params) -> net::awaitable<InputResult> {
        co_return co_await ask_client(state, session_id, sink, keepalive, std::move(method), std::move(params));
    };
}

// A 2026-07-28 subscriptions/listen request on a stdio/WebSocket connection
// (subscriptions.hpp): acknowledgment, then the wanted notifications tagged
// with the request id, until the client cancels it, the input ends or the
// server shuts down; only the last one gets the graceful-end response.
// Legacy (session-based) requests get Method not found, as before.
static net::awaitable<void> serve_listen_request(json rpc_req, const McpServerState& state, RpcSink sink,
                                                 SessionScope& scope) {
    const json id = rpc_req["id"];
    auto checked = check_mcp_request(rpc_req, state, scope.session_id());
    if (auto* error = std::get_if<json>(&checked)) {
        co_await sink(std::move(*error));
        co_return;
    }
    if (!std::get<RequestContext>(checked).modern) {
        co_await sink(make_rpc_error(id, -32601, "Method not found: subscriptions/listen"));
        co_return;
    }
    auto filter = mcp_subscriptions::parse_filter(rpc_req);
    if (auto* error = std::get_if<std::string>(&filter)) {
        co_await sink(make_rpc_error(id, -32602, "Invalid params: " + *error));
        co_return;
    }
    const NotificationFilter& wanted = std::get<NotificationFilter>(filter);
    auto opened = scope.open_listen(id, co_await net::this_coro::executor, wanted);
    if (!opened.channel) {
        co_await sink(make_rpc_error(id, opened.error_code, opened.error));
        co_return;
    }
    // Subscribed before the acknowledgment goes out, so nothing published
    // after it is missed; the channel holds it until then.
    co_await sink(mcp_subscriptions::acknowledgment(id, wanted));
    for (;;) {
        boost::system::error_code ec;
        json note = co_await opened.channel->async_receive(net::redirect_error(net::use_awaitable, ec));
        if (ec) break;  // cancelled, end of input, or shutdown
        co_await sink(mcp_subscriptions::tag_notification(std::move(note), id));
    }
    scope.close_listen(id);
    if (state.shutdown.is_shutting_down()) co_await sink(mcp_subscriptions::graceful_end(id, state.server_info));
}

net::awaitable<void> handle_rpc_text(std::string text, const McpServerState& state, RpcSink sink,
                                     std::string session_id, std::string bearer_token, SessionScope* scope) {
    json rpc_req = json::parse(text, nullptr, false);
    if (rpc_req.is_discarded() || !rpc_req.is_object()) {
        co_await sink(make_rpc_error(nullptr, -32700, "Parse error"));
        co_return;
    }

    if (is_rpc_response(rpc_req)) {  // the client answering our elicitation/create
        state.client_requests.deliver(session_id, rpc_req);
        co_return;
    }

    const std::string method = json_string_or(rpc_req, "method");
    auto id = rpc_req.find("id");
    if (id == rpc_req.end() || id->is_null()) {
        // Spec basic/patterns/subscriptions, "Cancellation": on stdio the
        // client ends a subscription with notifications/cancelled naming the
        // subscriptions/listen request. No response.
        if (scope && method == "notifications/cancelled" && rpc_req.contains("params") &&
            rpc_req["params"].is_object() && rpc_req["params"].contains("requestId")) {
            scope->close_listen(rpc_req["params"]["requestId"]);
        }
        // Notification (e.g. notifications/initialized): no response.
        co_await dispatch_mcp_request(rpc_req, state, nullptr, session_id, bearer_token);
        co_return;
    }

    if (scope && method == mcp_subscriptions::kMethod) {
        co_await serve_listen_request(std::move(rpc_req), state, std::move(sink), *scope);
        co_return;
    }

    ToolContext::ElicitCallback elicit;
    if (session_can_elicit(state, session_id)) elicit = make_elicit_callback(state, session_id, sink);
    ToolContext::ClientRequestCallback client_request;
    if (session_can_request(state, session_id)) client_request = make_client_request_callback(state, session_id, sink);
    json rpc_res = co_await dispatch_mcp_request(rpc_req, state, make_progress_callback(rpc_req, sink),
                                                 session_id, bearer_token, std::move(elicit),
                                                 make_log_callback(sink), std::move(client_request));
    co_await sink(std::move(rpc_res));
}

// Forwards server notifications (e.g. list_changed) to the peer until the
// subscription is closed or the sink fails. Only once the session has sent
// `initialize` (revisions up to 2025-11-25): a 2026-07-28 client never does,
// and it gets only what it asked for with subscriptions/listen ("The server
// MUST NOT send notification types the client has not explicitly
// requested").
static net::awaitable<void> forward_notifications(std::shared_ptr<NotificationHub::Channel> channel,
                                                  RpcSink sink, std::shared_ptr<InFlight> in_flight,
                                                  const McpServerState& state, std::string session_id) {
    for (;;) {
        boost::system::error_code ec;
        json note = co_await channel->async_receive(net::redirect_error(net::use_awaitable, ec));
        if (ec) break;  // unsubscribed / shutting down
        if (!state.sessions.initialize_received(session_id)) continue;
        try {
            co_await sink(std::move(note));
        } catch (const std::exception&) {
            break;  // peer gone; the read side ends the session
        }
    }
    in_flight->release();
}

net::awaitable<void> run_message_loop(SessionScope& scope, const McpServerState& state,
                                      MessageReader read_next, RpcSink send,
                                      std::string bearer_token, std::string transport_name) {
    auto executor = co_await net::this_coro::executor;
    const std::string& session_id = scope.session_id();
    auto in_flight = std::make_shared<InFlight>(executor);
    in_flight->add();
    net::co_spawn(executor,
                  forward_notifications(scope.subscribe_notifications(executor, session_id), send, in_flight, state,
                                        session_id),
                  net::detached);
    try {
        while (!state.shutdown.is_shutting_down()) {
            std::string message = co_await read_next();
            in_flight->add();
            net::co_spawn(
                executor,
                [message = std::move(message), &state, send, session_id, bearer_token,
                 in_flight, &scope]() -> net::awaitable<void> {
                    try {
                        co_await handle_rpc_text(message, state, send, session_id, bearer_token, &scope);
                    } catch (const std::exception&) {
                        // The response couldn't be written: the peer is gone,
                        // and the read side ends the session.
                    }
                    in_flight->release();
                },
                net::detached);
        }
    } catch (const boost::system::system_error& se) {
        if (!is_benign_disconnect(se.code())) {
            std::cerr << transport_name << " session error: " << se.code().message() << "\n";
        }
    } catch (const std::exception& e) {
        std::cerr << transport_name << " session aborted: " << e.what() << "\n";  // keep cleanup below reachable
    }

    // No answer to a question can arrive any more: open elicitations end as
    // "cancel". Stop forwarding notifications, then let running calls write
    // their responses (stdio: `printf '...' | mcp_server --stdio` still gets
    // every answer).
    state.client_requests.cancel_session(session_id);
    scope.stop_notifications();
    if (!in_flight->release()) {
        co_await in_flight->drained.async_receive(net::as_tuple(net::use_awaitable));
    }
}

SessionScope::SessionScope(McpServerState& state, std::string owned_session_id,
                           ShutdownCoordinator::CancelCallback close_connection,
                           net::any_io_executor close_executor)
    : state_(state), session_id_(std::move(owned_session_id)) {
    if (close_connection) {
        shutdown_id_ = state_.shutdown.register_session(std::move(close_connection), std::move(close_executor));
    }
}

SessionScope::~SessionScope() {
    stop_notifications();
    state_.shutdown.unregister_session(shutdown_id_);
    if (!session_id_.empty()) {
        state_.client_requests.cancel_session(session_id_);
        state_.sessions.terminate_session(session_id_);
    }
}

std::shared_ptr<NotificationHub::Channel> SessionScope::subscribe_notifications(net::any_io_executor executor,
                                                                               std::string resource_session) {
    stop_notifications();
    NotificationFilter filter = NotificationFilter::list_changes();
    if (!resource_session.empty()) {
        filter.resource_subscribed = [&sessions = state_.sessions,
                                      session = std::move(resource_session)](const std::string& uri) {
            return sessions.resource_subscribed(session, uri);
        };
    }
    auto [sub_id, channel] = state_.notifications.subscribe(std::move(executor), std::move(filter));
    subscription_ = sub_id;
    return channel;
}

SessionScope::ListenOpen SessionScope::open_listen(const json& id, net::any_io_executor executor,
                                                   NotificationFilter filter) {
    std::lock_guard<std::mutex> lock(listen_mutex_);
    const std::string key = id.dump();
    if (listens_.count(key)) {
        return {nullptr, -32600, "Invalid Request: a subscription with this id is already open"};
    }
    if (listens_.size() >= mcp_subscriptions::kMaxListensPerConnection) {
        return {nullptr, -32000, "Too many subscriptions on this connection"};
    }
    auto [sub_id, channel] = state_.notifications.subscribe_listen(std::move(executor), std::move(filter));
    if (!channel) return {nullptr, -32000, "Server busy: too many subscriptions. Try again later."};
    listens_.emplace(key, sub_id);
    return {std::move(channel), 0, ""};
}

bool SessionScope::close_listen(const json& id) {
    std::size_t sub_id = 0;
    {
        std::lock_guard<std::mutex> lock(listen_mutex_);
        auto it = listens_.find(id.dump());
        if (it == listens_.end()) return false;
        sub_id = it->second;
        listens_.erase(it);
    }
    state_.notifications.unsubscribe(sub_id);
    return true;
}

void SessionScope::stop_notifications() {
    if (subscription_) state_.notifications.unsubscribe(*subscription_);
    subscription_.reset();
    std::map<std::string, std::size_t> listens;
    {
        std::lock_guard<std::mutex> lock(listen_mutex_);
        listens.swap(listens_);
    }
    for (const auto& [key, sub_id] : listens) state_.notifications.unsubscribe(sub_id);
}

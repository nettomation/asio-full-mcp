// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/env.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/tool_registry.hpp"

// ============================================================================
// JSON-RPC message handling for message-based transports
//
// Shared by the WebSocket and stdio transports, which only differ in how
// bytes move. A transport opens a SessionScope, supplies a MessageReader
// (the next incoming message) and an RpcSink (writes one outgoing message,
// see make_serialized_sink()), and calls run_message_loop(): parsing, the
// notification-vs-request rule, concurrent requests, progress
// notifications, elicitation and the end-of-input cleanup all live here.
// stdio_transport.cpp is the smallest example of how the pieces fit.
//
// The HTTP transport frames messages itself (status codes and the session
// header are part of the protocol there) and uses bearer_token_from(),
// progress_token_of(), make_progress_callback(), make_log_callback(), make_elicit_callback(), make_client_request_callback(),
// session_can_elicit(), session_can_request(),
// sse_keepalive_interval(), is_benign_disconnect() and SessionScope from
// here. Differences are listed in docs/protocol.md "Transport differences": notably
// HTTP answers notifications with 202 without calling the dispatcher.
// ============================================================================

// Writes one outgoing JSON-RPC message (response or notification).
using RpcSink = std::function<net::awaitable<void>(json)>;

// Reads the next incoming JSON-RPC message (one WebSocket text frame, one
// stdio line). Ends the session by throwing (EOF, close frame, cancel).
using MessageReader = std::function<net::awaitable<std::string>()>;

// RpcSink that writes each message's JSON text with `write_text`, one
// message at a time (FIFO): concurrent tool calls, progress and server
// notifications share the connection without overlapping writes.
// `write_text` adds the framing (stdio: a newline; WebSocket: a text frame).
RpcSink make_serialized_sink(net::any_io_executor executor,
                             std::function<net::awaitable<void>(std::string)> write_text);

// Value of an "Authorization: Bearer ***" header, or "" if absent or not
// a Bearer credential. Used for HTTP requests and WebSocket upgrades.
std::string bearer_token_from(const http::request<http::string_body>& req);

// The peer left or the server closed the connection (EOF, reset, close
// frame, cancel at shutdown, deadline, TLS truncation): end quietly.
bool is_benign_disconnect(const boost::system::error_code& ec);

// The session's client declared form elicitation in initialize (the
// dispatcher records the capabilities in state.sessions), so its tool calls
// may ask the user. One rule for every transport.
bool session_can_elicit(const McpServerState& state, const std::string& session_id);

// The session's client declared `sampling` or `roots` in initialize, so its
// tool calls may send it sampling/createMessage or roots/list (each only if
// declared: ToolContext::can_ask()). One rule for every transport.
bool session_can_request(const McpServerState& state, const std::string& session_id);

// `notifications/progress` message for a streaming tool call.
json make_progress_notification(const json& progress_token, double progress,
                                double total, std::string message);

// The request's params._meta.progressToken (a string or an integer, kept with
// its exact JSON type), or nullopt when the request asks for no progress (no
// token, or a token of another type). Same rule for every transport and both
// protocol revisions.
std::optional<json> progress_token_of(const json& rpc_req);

// ToolContext progress callback for one request: sends notifications/progress
// carrying the request's _meta.progressToken via `sink`. Values that do not
// increase over the previous notification are dropped (spec: "The progress
// value MUST increase with each notification"). Returns nullptr when the
// request has no progress token: the tool still runs, and
// ctx.report_progress() is a no-op.
ToolContext::ProgressCallback make_progress_callback(const json& rpc_req, RpcSink sink);

// `notifications/message` (logging utility): {level, data} plus "logger"
// when not empty.
json make_log_notification(LogLevel level, json data, const std::string& logger);

// ToolContext log callback for one request: sends notifications/message via
// `sink`, the request's own stream. ToolContext::log() decides whether a
// message is wanted (request().log_level), so this one always sends.
ToolContext::LogCallback make_log_callback(RpcSink sink);

// How long a tool call waits for the client's answer to an elicitation or
// sampling request.
constexpr std::chrono::seconds kElicitationTimeout{600};

// Idle time after which an open event stream sends ": keepalive", so
// proxies don't drop it (Cloudflare: ~100 s). MCP_SSE_KEEPALIVE_SECONDS,
// default 25.
inline std::chrono::seconds sse_keepalive_interval() {
    static const std::chrono::seconds interval(env_long("MCP_SSE_KEEPALIVE_SECONDS", 25, 1));
    return interval;
}

// ToolContext elicit callback: sends elicitation/create through `sink`
// (tagged with an id from state.client_requests) and waits for the client's
// response, which the transport hands to state.client_requests.deliver().
// While waiting, `keepalive` (if set) runs every sse_keepalive_interval();
// HTTP uses it to keep the event stream from looking idle to proxies. An accepted answer is
// checked against the schema; a mismatch, an error response, a timeout or
// shutdown give "cancel".
ToolContext::ElicitCallback make_elicit_callback(const McpServerState& state, std::string session_id,
                                                 RpcSink sink,
                                                 std::function<net::awaitable<void>()> keepalive = nullptr);

// ToolContext client-request callback: sends sampling/createMessage or
// roots/list the same way (same id registry, keepalive, timeout and shutdown
// rules). An answer that does not fit the method (sampling: a string "role"
// and a "content"; roots: a "roots" array), an error response (e.g. the user
// rejected it), a timeout or shutdown give "cancel"; otherwise "accept" with
// the CreateMessageResult / ListRootsResult as content.
ToolContext::ClientRequestCallback make_client_request_callback(const McpServerState& state, std::string session_id,
                                                               RpcSink sink,
                                                               std::function<net::awaitable<void>()> keepalive = nullptr);

// Parses and dispatches one incoming JSON-RPC message. Malformed JSON gets
// a -32700 error; notifications (no id) are dispatched but get no response;
// requests get their response, with progress notifications in between for
// streaming tools and log messages (ToolContext::log()); responses (answers to our elicitation requests) go to
// state.client_requests. Tool calls may ask the user if
// session_can_elicit() (sampling/roots if session_can_request()) and the
// request is a legacy (session-based) one; the dispatcher replaces these
// callbacks for 2026-07-28 requests by a multi round-trip one
// (input_required.hpp).
// A coroutine: everything except `state` is taken by value so the frame owns
// it (callers may pass temporaries that die before the first resume).
// With `scope` (run_message_loop() passes its own), 2026-07-28
// subscriptions/listen requests are served on this connection: the
// acknowledgment and the tagged notifications go to `sink` until the
// client sends notifications/cancelled for the request, the input ends, or
// the server shuts down (then the graceful-end response). Without `scope`
// they get Method not found like any unknown method.
class SessionScope;
net::awaitable<void> handle_rpc_text(std::string text, const McpServerState& state, RpcSink sink,
                                     std::string session_id, std::string bearer_token,
                                     SessionScope* scope = nullptr);

// Ties a connection to the server for its lifetime: registers
// `close_connection` with the ShutdownCoordinator (SIGTERM calls it), owns
// the connection's notification subscription, its 2026-07-28
// subscriptions/listen subscriptions and, if given, its MCP session. The
// destructor always tears down in this order: notification and listen
// subscriptions, shutdown registration, the session's open questions, the
// session. Pass "" as `owned_session_id` when the connection only borrows
// a session (HTTP GET notification stream), and nullptr as
// `close_connection` when the connection is registered elsewhere.
class SessionScope {
public:
    // `close_executor`: the executor the connection runs on; shutdown runs
    // `close_connection` there (see ShutdownCoordinator::register_session).
    SessionScope(McpServerState& state, std::string owned_session_id,
                 ShutdownCoordinator::CancelCallback close_connection,
                 net::any_io_executor close_executor = {});
    ~SessionScope();
    SessionScope(const SessionScope&) = delete;
    SessionScope& operator=(const SessionScope&) = delete;

    const std::string& session_id() const noexcept { return session_id_; }

    // Subscribes to server notifications (e.g. list_changed): the channel
    // they arrive on, closed by stop_notifications(). run_message_loop()
    // forwards them; HTTP SSE writes them itself. With `resource_session`
    // the channel also gets notifications/resources/updated for the URIs
    // that session subscribed to (resources/subscribe, 2025-11-25).
    std::shared_ptr<NotificationHub::Channel> subscribe_notifications(net::any_io_executor executor,
                                                                      std::string resource_session = "");

    // Opens the subscriptions/listen subscription of request `id`
    // (subscriptions.hpp): a hub subscription with `filter`, counted against
    // the server-wide listen limit. Returns the channel, or nullptr and the
    // reason: `id` already names an open subscription of this connection
    // (-32600), or too many are open (here or server-wide; -32000).
    struct ListenOpen {
        std::shared_ptr<NotificationHub::Channel> channel;
        int error_code = 0;
        std::string error;
    };
    ListenOpen open_listen(const json& id, net::any_io_executor executor, NotificationFilter filter);

    // Ends the subscription of request `id` (its channel closes). Returns
    // false if there is none (e.g. already ended).
    bool close_listen(const json& id);

    // Ends the notification subscription and every listen subscription now
    // (the destructor does it too).
    void stop_notifications();

private:
    McpServerState& state_;
    std::string session_id_;
    std::size_t shutdown_id_ = 0;
    std::optional<std::size_t> subscription_;
    std::mutex listen_mutex_;  // handlers of one connection run concurrently
    std::map<std::string, std::size_t> listens_;  // request id (JSON text) -> hub subscription
};

// Serves the message-based session of `scope` until `read_next` throws or
// the server shuts down. Each message is handled in its own coroutine, so a
// slow tool, or one waiting for the user's answer, blocks neither the read
// that brings the answer nor a ping or the next request; responses carry
// their JSON-RPC id, so order doesn't matter. Server notifications are
// forwarded to `send` meanwhile once the session has sent `initialize`;
// 2026-07-28 clients get theirs from subscriptions/listen (handle_rpc_text). When input ends, the session's open
// questions end as "cancel" (no answer can arrive any more), forwarding
// stops, and the loop returns only after every handler and the forwarder
// have finished, so none outlives the transport objects `read_next` and
// `send` refer to. Unexpected read errors are logged as
// "<transport_name> session error".
// A coroutine: arguments other than scope/state are owned by the frame.
net::awaitable<void> run_message_loop(SessionScope& scope, const McpServerState& state,
                                      MessageReader read_next, RpcSink send,
                                      std::string bearer_token, std::string transport_name);

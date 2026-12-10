// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "http_mcp_endpoint.hpp"
#include "dispatcher.hpp"
#include "asio_full_mcp/env.hpp"
#include "http_request_metadata.hpp"
#include "http_sse.hpp"
#include "protocol_version.hpp"
#include "rate_limiter.hpp"
#include "rpc_session.hpp"
#include "subscriptions.hpp"
#include "asio_full_mcp/tool_registry.hpp"
#include "trusted_proxy.hpp"

#include <boost/asio/experimental/awaitable_operators.hpp>
#include <array>

HttpResponse mcp_error_response(unsigned int version, http::status status, bool keep_alive,
                                const std::string& message) {
    auto res = json_response(version, status, json{
        {"jsonrpc", "2.0"},
        {"error", {{"code", -32000}, {"message", message}}}
    });
    res.keep_alive(keep_alive);
    return res;
}

bool is_initialize(const http::request<http::string_body>& req) {
    if (req.method() != http::verb::post) return false;
    json body = json::parse(req.body(), nullptr, false);
    return body.is_object() && json_string_or(body, "method") == "initialize";
}

// ============================================================================
// Session admission
// ============================================================================

// Per-client limit on MCP `initialize` (new sessions): default 30/min per IP,
// 600/min overall. Tunables MCP_INIT_MAX_PER_MINUTE / MCP_INIT_GLOBAL_PER_MINUTE.
static RateLimiter& initialize_limiter() {
    static RateLimiter instance(
        static_cast<std::size_t>(env_long("MCP_INIT_MAX_PER_MINUTE", 30, 1)),
        std::chrono::seconds(60),
        static_cast<std::size_t>(env_long("MCP_INIT_GLOBAL_PER_MINUTE", 600, 1)));
    return instance;
}

template <typename AsyncStream>
net::awaitable<std::string> admit_new_session(AsyncStream& stream, const http::request<http::string_body>& req,
                                              McpServerState& state, std::string protocol_version,
                                              json client_info) {
    const std::string client = client_key(peer_address(stream), req);
    const auto decision = initialize_limiter().check_and_record(client);
    if (decision.allowed) {
        std::string session_id = state.sessions.create_session(std::move(protocol_version), std::move(client_info));
        if (!session_id.empty()) co_return session_id;
    }
    auto res = text_response(req.version(),
                             decision.allowed ? http::status::service_unavailable : http::status::too_many_requests,
                             decision.allowed ? "Server busy: session limit reached. Try again later."
                                              : "Too many new sessions. Try again later.",
                             false);
    res.set(http::field::retry_after, decision.allowed ? std::string("60")
                                                       : std::to_string(decision.retry_after.count()));
    co_await send_response(stream, std::move(res));
    co_return "";
}

// ============================================================================
// Notification streams: GET /mcp (2025-11-25 and earlier) and
// subscriptions/listen (2026-07-28)
// ============================================================================

// Serves `channel` (a subscription owned by `scope`) as a chunked SSE
// response until the client leaves or the server shuts down; the connection
// closes afterwards. With `listen_id` it is the subscriptions/listen stream of
// that request (subscriptions.hpp): the acknowledgment first, every
// notification tagged with the id, and at shutdown the graceful-end response
// before the final chunk. Idle streams get a keepalive comment every
// sse_keepalive_interval().
template <typename AsyncStream>
static net::awaitable<void> serve_notification_stream(AsyncStream& stream, unsigned int http_version,
                                                      McpServerState& state, SessionScope& scope,
                                                      std::shared_ptr<NotificationHub::Channel> channel,
                                                      const json* listen_id, const NotificationFilter* filter) {
    auto res = sse_response_header(http_version);
    res.chunked(true);
    res.keep_alive(false);
    http::response_serializer<http::empty_body> sr{res};
    co_await http::async_write_header(stream, sr, net::use_awaitable);

    auto executor = co_await net::this_coro::executor;

    // Two halves run concurrently on this connection's strand:
    //  - writer: forwards notifications from the channel to the client;
    //  - watcher: keeps a read pending on the socket so a client disconnect
    //    (EOF/reset) is noticed even when no notification is ever sent.
    //    Without it the stream parks in async_receive() forever and the
    //    socket lingers in CLOSE-WAIT. On disconnect it closes the channel,
    //    which ends the writer; when the writer ends it cancels the read.
    bool peer_closed = false;

    auto writer = [&]() -> net::awaitable<void> {
        using namespace net::experimental::awaitable_operators;
        const auto kKeepalive = sse_keepalive_interval();
        net::steady_timer keepalive(executor);
        try {
            if (listen_id) co_await send_chunked_sse_event(stream, mcp_subscriptions::acknowledgment(*listen_id, *filter));
            while (!state.shutdown.is_shutting_down() && !peer_closed) {
                boost::system::error_code ec;
                keepalive.expires_after(kKeepalive);
                auto which = co_await (
                    channel->async_receive(net::redirect_error(net::use_awaitable, ec)) ||
                    keepalive.async_wait(net::use_awaitable)
                );
                if (which.index() == 1) {  // idle: send a keepalive comment
                    co_await send_chunked_sse_keepalive(stream);
                    continue;
                }
                if (ec) break;
                json note = std::get<0>(std::move(which));
                if (listen_id) note = mcp_subscriptions::tag_notification(std::move(note), *listen_id);
                co_await send_chunked_sse_event(stream, note);
            }
        } catch (const beast::system_error&) {
            peer_closed = true;  // write failed: connection is gone
        }
        boost::system::error_code cancel_ec;
        beast::get_lowest_layer(stream).socket().cancel(cancel_ec);  // wake the watcher
    };

    auto watcher = [&]() -> net::awaitable<void> {
        std::array<char, 512> sink{};
        for (;;) {
            boost::system::error_code ec;
            co_await stream.async_read_some(net::buffer(sink),
                                            net::redirect_error(net::use_awaitable, ec));
            if (ec == net::error::operation_aborted) break;  // writer finished first
            if (ec) {                                         // EOF / reset: client left
                peer_closed = true;
                scope.stop_notifications();                   // closes channel -> ends writer
                break;
            }
            // A client sending bytes on an SSE stream is unexpected; ignore them.
        }
    };

    {
        using namespace net::experimental::awaitable_operators;
        co_await (writer() && watcher());
    }

    scope.stop_notifications();

    if (peer_closed) co_return;  // nothing to terminate; the session closes the socket

    boost::system::error_code ec;
    if (listen_id && state.shutdown.is_shutting_down()) {
        // Spec "Graceful Closure": the server ends the subscription with a
        // response to the listen request before closing the stream.
        const std::string chunk = format_http_chunk(
            "event: message\ndata: " + mcp_subscriptions::graceful_end(*listen_id, state.server_info).dump() + "\n\n");
        co_await net::async_write(stream, net::buffer(chunk), net::redirect_error(net::use_awaitable, ec));
        if (ec) co_return;
    }
    co_await net::async_write(
        stream,
        net::buffer(std::string_view("0\r\n\r\n")),
        net::redirect_error(net::use_awaitable, ec)
    );
}

template <typename AsyncStream>
net::awaitable<void> handle_notification_stream(AsyncStream& stream, unsigned int http_version,
                                                McpServerState& state, std::string session_id) {
    auto executor = co_await net::this_coro::executor;
    // Borrows no session and is registered for shutdown by its connection;
    // the scope owns only the subscription. A valid Mcp-Session-Id also
    // brings that session's resource updates (resources/subscribe).
    SessionScope scope(state, "", nullptr);
    if (!state.session_tracking_enabled || !state.sessions.validate_and_touch(session_id)) session_id.clear();
    auto channel = scope.subscribe_notifications(executor, std::move(session_id));
    co_await serve_notification_stream(stream, http_version, state, scope, std::move(channel), nullptr, nullptr);
}

// A 2026-07-28 subscriptions/listen POST (its _meta already checked): an
// invalid filter gets -32602, a full server 503 + Retry-After; otherwise the
// response is the subscription's SSE stream. Each listen needs its own
// connection, which closes when the stream ends.
template <typename AsyncStream>
static net::awaitable<bool> handle_listen_post(AsyncStream& stream, const http::request<http::string_body>& req,
                                               const json& rpc_req, McpServerState& state, bool keep_alive) {
    const json id = rpc_req.at("id");
    auto parsed = mcp_subscriptions::parse_filter(rpc_req);
    if (auto* error = std::get_if<std::string>(&parsed)) {
        auto res = json_response(req.version(), http::status::ok, make_rpc_error(id, -32602, "Invalid params: " + *error));
        res.keep_alive(keep_alive);
        co_return co_await send_response(stream, std::move(res));
    }
    const NotificationFilter filter = std::get<NotificationFilter>(std::move(parsed));
    SessionScope scope(state, "", nullptr);  // the connection is registered for shutdown already
    auto opened = scope.open_listen(id, co_await net::this_coro::executor, filter);
    if (!opened.channel) {
        auto res = json_response(req.version(), http::status::service_unavailable,
                                 make_rpc_error(id, opened.error_code, opened.error));
        res.set(http::field::retry_after, "60");
        res.keep_alive(false);
        co_return co_await send_response(stream, std::move(res));
    }
    co_await serve_notification_stream(stream, req.version(), state, scope, std::move(opened.channel), &id, &filter);
    co_return false;
}

// ============================================================================
// DELETE /mcp
// ============================================================================

template <typename AsyncStream>
net::awaitable<bool> handle_mcp_delete(AsyncStream& stream, const http::request<http::string_body>& req,
                                       McpServerState& state, bool keep_alive) {
    if (!state.session_tracking_enabled) {
        co_return co_await send_response(stream, text_response(req.version(), http::status::method_not_allowed,
                                                               "", keep_alive));
    }
    auto it = req.find(kMcpSessionHeader);
    if (it == req.end() || it->value().empty()) {
        co_return co_await send_response(stream, mcp_error_response(req.version(), http::status::bad_request,
                                                                    keep_alive, "Missing Mcp-Session-Id header"));
    }
    if (!state.sessions.terminate_session(std::string(it->value()))) {
        co_return co_await send_response(stream, mcp_error_response(req.version(), http::status::not_found,
                                                                    keep_alive, "Session not found or expired"));
    }
    co_return co_await send_response(stream, text_response(req.version(), http::status::no_content, "", keep_alive));
}

// ============================================================================
// POST /mcp
// ============================================================================

static http::status stateless_status(const json& rpc_res);

// tools/call over HTTP, for calls that may stream (progress, log messages,
// elicitation or sampling). Progress is sent only when the request carries
// params._meta.progressToken (make_progress_callback()), log messages only
// when the client asked for a log level (ToolContext::log()); `stream_now`
// starts the event stream before the tool runs, otherwise the first message
// starts it. A call that sent nothing is answered as plain JSON (with the
// 2026-07-28 status mapping when `stateless`).
template <typename AsyncStream>
static net::awaitable<bool> handle_tool_call(
    AsyncStream& stream, const http::request<http::string_body>& req, const json& rpc_req,
    const McpServerState& state, bool keep_alive, const std::string& session_id,
    const std::string& bearer_token, bool stream_now, bool may_elicit, bool may_request, bool stateless
) {
    ToolCallReply<AsyncStream> reply(stream, req.version(), keep_alive, session_id, state);
    if (stream_now) co_await reply.start_stream();
    RpcSink send_event = [&reply](json message) -> net::awaitable<void> { co_await reply.send_event(message); };
    ToolContext::ElicitCallback elicit;
    if (may_elicit) {
        elicit = make_elicit_callback(state, session_id, send_event,
                                      [&reply]() -> net::awaitable<void> { co_await reply.send_keepalive(); });
    }
    ToolContext::ClientRequestCallback client_request;
    if (may_request) {
        client_request = make_client_request_callback(
            state, session_id, send_event, [&reply]() -> net::awaitable<void> { co_await reply.send_keepalive(); });
    }
    json rpc_res = co_await dispatch_mcp_request(rpc_req, state,
                                                 make_progress_callback(rpc_req, send_event),
                                                 session_id, bearer_token, std::move(elicit),
                                                 make_log_callback(send_event), std::move(client_request));
    co_return co_await reply.finish(rpc_res, stateless ? stateless_status(rpc_res) : http::status::ok);
}

// ============================================================================
// POST /mcp, revision 2026-07-28: no session
// ============================================================================

// Per-client limit on sessionless (2026-07-28) requests. A legacy client pays
// the initialize limit once per session; a sessionless client has no
// session, so every request is admitted here instead: default 600/min per IP,
// 6000/min overall. Tunables MCP_STATELESS_MAX_PER_MINUTE /
// MCP_STATELESS_GLOBAL_PER_MINUTE.
static RateLimiter& stateless_request_limiter() {
    static RateLimiter instance(
        static_cast<std::size_t>(env_long("MCP_STATELESS_MAX_PER_MINUTE", 600, 1)),
        std::chrono::seconds(60),
        static_cast<std::size_t>(env_long("MCP_STATELESS_GLOBAL_PER_MINUTE", 6000, 1)));
    return instance;
}

// HTTP status of a 2026-07-28 JSON-RPC answer (spec streamable-http,
// "Protocol Version Header", and basic, "Per-request protocol fields"):
// unknown method 404; unsupported version, header mismatch and a missing
// required client capability 400. (Malformed _meta, also -32602 + 400, is
// answered before dispatch: check_mcp_request(); other -32602 errors such as
// an unknown tool stay 200.)
static http::status stateless_status(const json& rpc_res) {
    auto error = rpc_res.find("error");
    if (error == rpc_res.end() || !error->is_object()) return http::status::ok;
    const int code = error->value("code", 0);
    if (code == -32601) return http::status::not_found;
    if (code == kUnsupportedProtocolVersionCode || code == kHeaderMismatchCode ||
        code == kMissingRequiredClientCapabilityCode) {
        return http::status::bad_request;
    }
    return http::status::ok;
}

// One 2026-07-28 message: every request stands alone. No Mcp-Session-Id is
// required, read or issued; the dispatcher builds the request context from
// params._meta. Answers like the legacy POST (JSON, or an SSE stream for
// calls to progress-streaming tools that carry a progressToken), but never
// asks the client anything (no server-initiated requests in this revision;
// an MRTR retry is a new request with its own _meta and progressToken).
template <typename AsyncStream>
static net::awaitable<bool> handle_stateless_post(AsyncStream& stream, const http::request<http::string_body>& req,
                                                  const json& rpc_req, McpServerState& state, bool keep_alive) {
    auto header = [&req](std::string_view name) -> std::optional<std::string> {
        auto it = req.find(name);
        if (it == req.end()) return std::nullopt;
        return std::string(it->value());
    };
    if (auto mismatch = validate_request_metadata(rpc_req, header)) {
        auto res = json_response(req.version(), http::status::bad_request, *mismatch);
        res.keep_alive(keep_alive);
        co_return co_await send_response(stream, std::move(res));
    }
    const auto decision = stateless_request_limiter().check_and_record(client_key(peer_address(stream), req));
    if (!decision.allowed) {
        auto res = json_response(req.version(), http::status::too_many_requests,
                                 make_rpc_error(rpc_id_or_null(rpc_req), -32000, "Too many requests. Try again later."));
        res.set(http::field::retry_after, std::to_string(decision.retry_after.count()));
        res.keep_alive(keep_alive);
        co_return co_await send_response(stream, std::move(res));
    }
    // "The client MUST NOT send JSON-RPC responses" in this revision.
    if (is_rpc_response(rpc_req)) {
        auto res = json_response(req.version(), http::status::bad_request,
                                 make_rpc_error(nullptr, -32600, "Invalid Request: responses are not accepted"));
        res.keep_alive(keep_alive);
        co_return co_await send_response(stream, std::move(res));
    }
    if (!rpc_req.contains("id") || rpc_req["id"].is_null()) {
        co_return co_await send_response(stream, text_response(req.version(), http::status::accepted, "", keep_alive));
    }

    // Malformed _meta (-32602) and missing required client capabilities
    // (-32021) are 400, also for tools that would stream.
    auto checked = check_mcp_request(rpc_req, state, "");
    if (auto* error = std::get_if<json>(&checked)) {
        auto res = json_response(req.version(), http::status::bad_request, *error);
        res.keep_alive(keep_alive);
        co_return co_await send_response(stream, std::move(res));
    }
    // Log messages only for a request whose _meta asks for a log level.
    const bool may_log = std::get<RequestContext>(checked).log_level.has_value();

    const std::string bearer_token = bearer_token_from(req);
    const std::string method = json_string_or(rpc_req, "method");
    if (method == mcp_subscriptions::kMethod) {
        co_return co_await handle_listen_post(stream, req, rpc_req, state, keep_alive);
    }
    if (method == "tools/call" && rpc_req.contains("params") && rpc_req["params"].is_object()) {
        const ToolDefinition* tool = state.tools.find_tool(json_string_or(rpc_req["params"], "name"));
        const bool streams = tool && tool->streams_progress && progress_token_of(rpc_req);
        if (tool && (streams || may_log)) {
            co_return co_await handle_tool_call(stream, req, rpc_req, state, keep_alive, "", bearer_token,
                                                streams, false, false, true);
        }
    }
    json rpc_res = co_await dispatch_mcp_request(rpc_req, state, nullptr, "", bearer_token);
    auto res = json_response(req.version(), stateless_status(rpc_res), rpc_res);
    res.keep_alive(keep_alive);
    co_return co_await send_response(stream, std::move(res));
}

// ============================================================================
// POST /mcp, revisions up to 2025-11-25: sessions
// ============================================================================

// One JSON-RPC message. A 2026-07-28 request (MCP-Protocol-Version header or
// _meta protocolVersion) is served without a session above. Otherwise
// enforces the session lifecycle (initialize creates a
// session, everything else must present a valid Mcp-Session-Id), then
// answers with JSON, or with a chunked SSE stream for tool calls that report
// progress (the request carries a progressToken) or ask the user.
// Notifications get 202 without a body.
template <typename AsyncStream>
net::awaitable<bool> handle_mcp_post(AsyncStream& stream, const http::request<http::string_body>& req,
                                     McpServerState& state, bool keep_alive) {
    json rpc_req = json::parse(req.body(), nullptr, false);
    if (rpc_req.is_discarded() || !rpc_req.is_object()) {
        auto res = json_response(req.version(), http::status::bad_request, make_rpc_error(nullptr, -32700, "Parse error"));
        res.keep_alive(false);
        co_return co_await send_response(stream, std::move(res));
    }

    {
        auto version = req.find(kProtocolVersionHeader);
        if (is_stateless_request(rpc_req, version == req.end() ? std::string_view() : std::string_view(version->value()))) {
            co_return co_await handle_stateless_post(stream, req, rpc_req, state, keep_alive);
        }
    }

    const std::string method = json_string_or(rpc_req, "method");
    const std::string bearer_token = bearer_token_from(req);
    std::string session_id;
    if (auto it = req.find(kMcpSessionHeader); it != req.end()) session_id = std::string(it->value());

    if (state.session_tracking_enabled) {
        if (method == "initialize") {
            const json params = rpc_req.value("params", json::object());
            json client_info = params.is_object() ? params.value("clientInfo", json::object()) : json::object();
            // The dispatcher records the capabilities when it answers initialize.
            session_id = co_await admit_new_session(
                stream, req, state,
                negotiate_protocol_version(params.is_object() ? json_string_or(params, "protocolVersion") : ""),
                std::move(client_info));
            if (session_id.empty()) co_return false;  // 429/503 already sent
        } else if (session_id.empty()) {
            co_return co_await send_response(stream, mcp_error_response(req.version(), http::status::bad_request,
                keep_alive, "Bad Request: Missing required Mcp-Session-Id header"));
        } else if (!state.sessions.validate_and_touch(session_id)) {
            // Per MCP spec, HTTP 404 signals the client to re-initialize.
            co_return co_await send_response(stream, mcp_error_response(req.version(), http::status::not_found,
                keep_alive, "Session not found or expired; please re-initialize"));
        } else if (method == "notifications/initialized") {
            state.sessions.mark_initialized(session_id);
        }
    }

    // The client answering our elicitation/create or sampling/createMessage
    // (sent on a tool call's event stream). Accepted with 202 like a notification.
    if (is_rpc_response(rpc_req)) {
        state.client_requests.deliver(session_id, rpc_req);
        auto res = text_response(req.version(), http::status::accepted, "", keep_alive);
        if (!session_id.empty()) res.set(kMcpSessionHeader, session_id);
        co_return co_await send_response(stream, std::move(res));
    }

    // Tool calls that report progress (only when the client asked for it with
    // a progressToken), may log (the session sent logging/setLevel), or may
    // ask the user, the client's LLM or its roots (elicitation, sampling,
    // roots/list: needs a
    // session, so the answer can be matched to the question), can answer as
    // an event stream.
    if (method == "tools/call" && rpc_req.contains("params") && rpc_req["params"].is_object() &&
        rpc_req.contains("id") && !rpc_req["id"].is_null()) {
        const ToolDefinition* tool = state.tools.find_tool(json_string_or(rpc_req["params"], "name"));
        const bool may_elicit = state.session_tracking_enabled && session_can_elicit(state, session_id);
        const bool may_request = state.session_tracking_enabled && session_can_request(state, session_id);
        const bool streams = tool && tool->streams_progress && progress_token_of(rpc_req).has_value();
        const bool may_log = state.session_tracking_enabled && state.sessions.log_level(session_id).has_value();
        if (tool && (streams || may_elicit || may_request || may_log)) {
            co_return co_await handle_tool_call(stream, req, rpc_req, state, keep_alive, session_id,
                                                bearer_token, streams, may_elicit, may_request, false);
        }
    }

    auto res = text_response(req.version(), http::status::ok, "", keep_alive);
    if (!session_id.empty()) res.set(kMcpSessionHeader, session_id);
    if (!rpc_req.contains("id") || rpc_req["id"].is_null()) {
        res.result(http::status::accepted);  // notification: no response body
    } else {
        json rpc_res = co_await dispatch_mcp_request(rpc_req, state, nullptr, session_id, bearer_token);
        res.set(http::field::content_type, "application/json");
        res.body() = rpc_res.dump();
    }
    co_return co_await send_response(stream, std::move(res));
}

// ============================================================================
// Instantiations for the two connection types
// ============================================================================

#define MCP_ENDPOINT_INSTANTIATE(Stream)                                                                       \
    template net::awaitable<bool> handle_mcp_post(Stream&, const http::request<http::string_body>&,            \
                                                  McpServerState&, bool);                                      \
    template net::awaitable<void> handle_notification_stream(Stream&, unsigned int, McpServerState&,          \
                                                             std::string);                                    \
    template net::awaitable<bool> handle_mcp_delete(Stream&, const http::request<http::string_body>&,          \
                                                    McpServerState&, bool);                                    \
    template net::awaitable<std::string> admit_new_session(Stream&, const http::request<http::string_body>&,   \
                                                           McpServerState&, std::string, json);

MCP_ENDPOINT_INSTANTIATE(PlainHttpStream)
MCP_ENDPOINT_INSTANTIATE(TlsHttpStream)

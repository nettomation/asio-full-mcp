// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "http_stream.hpp"
#include "asio_full_mcp/server_state.hpp"

// ============================================================================
// Chunked SSE streams
//
// Tool calls that report progress or ask the user (POST /mcp) and the
// long-lived notification stream (GET /mcp) are sent as Server-Sent Events
// over a chunked response. This file has the framing and ToolCallReply,
// which decides per tool call between a plain JSON response and a stream.
// ============================================================================

// One HTTP/1.1 chunk: hex size, CRLF, payload, CRLF.
std::string format_http_chunk(std::string_view payload);

// Header of an SSE response (Server, Content-Type: text/event-stream,
// Cache-Control: no-cache). The caller adds the session id, chunked and
// keep-alive.
http::response<http::empty_body> sse_response_header(unsigned int http_version);

template <typename AsyncStream>
net::awaitable<void> send_chunked_sse_event(AsyncStream& stream, const json& payload) {
    std::string sse_frame = "event: message\ndata: " + payload.dump() + "\n\n";
    std::string chunk = format_http_chunk(sse_frame);
    co_await net::async_write(stream, net::buffer(chunk), net::use_awaitable);
}

// SSE comment line: ignored by clients, but keeps proxies such as Cloudflare
// (which drop idle streams after ~100 s) from closing the connection.
template <typename AsyncStream>
net::awaitable<void> send_chunked_sse_keepalive(AsyncStream& stream) {
    const std::string chunk = format_http_chunk(": keepalive\n\n");
    co_await net::async_write(stream, net::buffer(chunk), net::use_awaitable);
}

template <typename AsyncStream>
net::awaitable<void> send_chunked_terminator(AsyncStream& stream) {
    static constexpr std::string_view kFinalChunk = "0\r\n\r\n";
    co_await net::async_write(stream, net::buffer(kFinalChunk), net::use_awaitable);
}

// The reply to one tools/call POST. A tool call may send messages before its
// result: progress notifications, log messages, or an elicitation/create
// request asking the user something. Those need a text/event-stream response, started on
// the first such message (right away for tools that stream progress when
// the request carries a progressToken); a call that sends nothing else gets
// a plain JSON response.
template <typename AsyncStream>
class ToolCallReply {
public:
    ToolCallReply(AsyncStream& stream, unsigned int http_version, bool keep_alive, std::string session_id,
                  const McpServerState& state)
        : stream_(stream), http_version_(http_version), keep_alive_(keep_alive),
          session_id_(std::move(session_id)), state_(state) {}

    // One message as an SSE event, starting the stream if needed.
    net::awaitable<void> send_event(const json& message) {
        if (!header_sent_) co_await start_stream();
        co_await send_chunked_sse_event(stream_, message);
    }

    // SSE comment, so proxies don't take a stream waiting for the user as idle.
    net::awaitable<void> send_keepalive() {
        if (!header_sent_) co_return;
        co_await send_chunked_sse_keepalive(stream_);
    }

    // The JSON-RPC response; ends the stream if one was started. Returns
    // whether the connection stays open. `status` applies only to a plain
    // JSON response (a started stream is already 200).
    net::awaitable<bool> finish(const json& rpc_response, http::status status = http::status::ok) {
        if (header_sent_) {
            co_await send_chunked_sse_event(stream_, rpc_response);
            co_await send_chunked_terminator(stream_);
            co_return stream_keep_alive_;
        }
        auto res = json_response(http_version_, status, rpc_response);
        res.keep_alive(keep_alive_);
        if (!session_id_.empty()) res.set(kMcpSessionHeader, session_id_);
        co_return co_await send_response(stream_, std::move(res));
    }

    net::awaitable<void> start_stream() {
        auto res = sse_response_header(http_version_);
        if (!session_id_.empty()) res.set(kMcpSessionHeader, session_id_);
        res.chunked(true);
        stream_keep_alive_ = keep_alive_ && !state_.shutdown.is_shutting_down();
        res.keep_alive(stream_keep_alive_);
        http::response_serializer<http::empty_body> sr{res};
        co_await http::async_write_header(stream_, sr, net::use_awaitable);
        header_sent_ = true;
    }

private:
    AsyncStream& stream_;
    unsigned int http_version_;
    bool keep_alive_;
    bool stream_keep_alive_ = false;
    bool header_sent_ = false;
    std::string session_id_;
    const McpServerState& state_;
};

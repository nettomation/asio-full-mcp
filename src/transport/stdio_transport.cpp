// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "protocol_version.hpp"
#include "stdio_transport.hpp"
#include "rpc_session.hpp"

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>

using stdio_stream = net::posix::stream_descriptor;

net::awaitable<void> run_stdio_loop(McpServerState& state) {
    auto executor = co_await net::this_coro::executor;

    int in_fd = ::dup(STDIN_FILENO);
    int out_fd = ::dup(STDOUT_FILENO);
    if (in_fd < 0 || out_fd < 0) {
        std::cerr << "Failed to duplicate POSIX stdio file descriptors\n";
        co_return;
    }
    stdio_stream stdin_stream(executor, in_fd);
    auto stdout_stream = std::make_shared<stdio_stream>(executor, out_fd);

    // One process talks to exactly one peer over stdin/stdout; it still gets
    // a regular MCP session id so ToolContext::session_id() means the same on
    // every transport.
    SessionScope scope(state, state.sessions.create_session(std::string(kDefaultProtocolVersion), json::object()),
                       [&stdin_stream]() {
                           boost::system::error_code ec;
                           stdin_stream.cancel(ec);
                           stdin_stream.close(ec);
                       }, executor);

    RpcSink send_line = make_serialized_sink(executor, [stdout_stream](std::string text) -> net::awaitable<void> {
        text += '\n';
        co_await net::async_write(*stdout_stream, net::buffer(text), net::use_awaitable);
    });
    net::streambuf read_buf;
    MessageReader read_line = [&stdin_stream, &read_buf]() -> net::awaitable<std::string> {
        for (;;) {
            co_await net::async_read_until(stdin_stream, read_buf, '\n', net::use_awaitable);
            std::istream is(&read_buf);
            std::string line;
            std::getline(is, line);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) co_return line;
        }
    };
    // stdio has no headers, hence no bearer token.
    co_await run_message_loop(scope, state, read_line, send_line, "", "stdio");
}

#elif defined(_WIN32)
#include <boost/asio/experimental/concurrent_channel.hpp>

#include <windows.h>

// Windows: a client starts the server with anonymous pipes (or a console) as
// stdin/stdout. Those handles do not support overlapped I/O, so Asio's
// windows::stream_handle cannot read them asynchronously (the server never
// answered an interactive client). Instead a dedicated thread reads stdin
// with blocking ReadFile() and hands the bytes to the session through a
// channel; answers are written with blocking WriteFile(), one at a time
// (make_serialized_sink).
namespace {

using StdinChannel = net::experimental::concurrent_channel<void(boost::system::error_code, std::string)>;

// Shared by the session and the reader thread. Once `closed` is set (under
// the mutex) the reader thread never touches the channel again, so the
// io_context may go away while the thread is still blocked in ReadFile().
struct StdinPipe {
    explicit StdinPipe(net::any_io_executor executor) : channel(std::move(executor), 16) {}

    // Hands one result to the session; false once the session is gone.
    bool deliver(boost::system::error_code ec, std::string bytes) {
        for (;;) {
            {
                std::lock_guard lock(mutex);
                if (closed) return false;
                if (channel.try_send(ec, bytes)) return true;
            }
            // Channel full: the session is busy; wait instead of reading more.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    void close() {
        std::lock_guard lock(mutex);
        closed = true;
        channel.close();
    }

    std::mutex mutex;
    bool closed = false;
    StdinChannel channel;
};

// Reads stdin until end of input. Detached: a blocking ReadFile() cannot be
// interrupted portably; the process ends right after the stdio session, and
// with it this thread.
void start_stdin_reader(std::shared_ptr<StdinPipe> pipe) {
    std::thread([pipe = std::move(pipe)]() {
        const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        std::string buffer(64 * 1024, '\0');
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(in, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) || got == 0) {
                // ERROR_BROKEN_PIPE (writer closed the pipe) or 0 bytes: end of input.
                pipe->deliver(net::error::eof, {});
                return;
            }
            if (!pipe->deliver({}, buffer.substr(0, got))) return;
        }
    }).detach();
}

void write_all(HANDLE out, const std::string& text) {
    const char* data = text.data();
    std::size_t left = text.size();
    while (left > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(left, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(out, data, chunk, &written, nullptr)) {
            throw boost::system::system_error(net::error::broken_pipe, "stdout");
        }
        data += written;
        left -= written;
    }
}

}  // namespace

net::awaitable<void> run_stdio_loop(McpServerState& state) {
    auto executor = co_await net::this_coro::executor;

    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetStdHandle(STD_INPUT_HANDLE) == INVALID_HANDLE_VALUE || out == INVALID_HANDLE_VALUE) {
        std::cerr << "No usable Windows standard handles\n";
        co_return;
    }
    auto stdin_pipe = std::make_shared<StdinPipe>(executor);
    // However the session ends, the reader thread stops using the channel.
    struct CloseOnExit {
        std::shared_ptr<StdinPipe> pipe;
        ~CloseOnExit() { pipe->close(); }
    } close_on_exit{stdin_pipe};
    start_stdin_reader(stdin_pipe);

    // One process talks to exactly one peer over stdin/stdout; it still gets
    // a regular MCP session id so ToolContext::session_id() means the same on
    // every transport. Shutdown closes the channel, which ends read_line().
    SessionScope scope(state, state.sessions.create_session(std::string(kDefaultProtocolVersion), json::object()),
                       [stdin_pipe]() { stdin_pipe->close(); }, executor);

    RpcSink send_line = make_serialized_sink(executor, [out](std::string text) -> net::awaitable<void> {
        text += '\n';
        write_all(out, text);
        co_return;
    });
    std::string pending;
    MessageReader read_line = [stdin_pipe, &pending]() -> net::awaitable<std::string> {
        for (;;) {
            if (const auto newline = pending.find('\n'); newline != std::string::npos) {
                std::string line = pending.substr(0, newline);
                pending.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty()) co_return line;
                continue;
            }
            auto [ec, bytes] = co_await stdin_pipe->channel.async_receive(net::as_tuple(net::use_awaitable));
            // A closed channel (shutdown) ends the session like end of input.
            if (ec) throw boost::system::system_error(ec == net::error::eof ? ec : net::error::operation_aborted);
            pending += bytes;
        }
    };
    // stdio has no headers, hence no bearer token.
    co_await run_message_loop(scope, state, read_line, send_line, "", "stdio");
}
#endif

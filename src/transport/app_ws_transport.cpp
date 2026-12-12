// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "app_ws_transport.hpp"
#include "http_stream.hpp"
#include "rpc_session.hpp"

#include <boost/beast/websocket/ssl.hpp>

#include <cctype>
#include <deque>

namespace websocket = beast::websocket;

bool websocket_same_origin(std::string_view origin, std::string_view host) {
    auto lower = [](std::string_view s) {
        std::string out(s);
        for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    };
    const std::string o = lower(origin);
    const std::string h = lower(host);
    const auto sep = o.find("://");
    if (sep == std::string::npos || h.empty()) return false;
    const std::string scheme = o.substr(0, sep);
    const std::string authority = o.substr(sep + 3);
    // An Origin is scheme://host[:port], nothing else ("null" has no "://").
    if (authority.empty() || authority.find_first_of("/?#@ ") != std::string::npos) return false;
    const std::string default_port = (scheme == "https" || scheme == "wss") ? "443"
                                     : (scheme == "http" || scheme == "ws") ? "80"
                                                                            : "";
    if (default_port.empty()) return false;
    auto without_default_port = [&](std::string a) {
        const auto colon = a.rfind(':');
        const auto bracket = a.rfind(']');  // IPv6 literal: "[::1]:443"
        if (colon != std::string::npos && (bracket == std::string::npos || colon > bracket) &&
            a.compare(colon + 1, std::string::npos, default_port) == 0) {
            a.erase(colon);
        }
        return a;
    };
    return without_default_port(authority) == without_default_port(h);
}

namespace {

std::atomic<std::uint64_t> next_connection_id{1};

QueryParams query_of(std::string_view target) {
    const auto q = target.find('?');
    return QueryParams(q == std::string_view::npos ? std::string_view{} : target.substr(q + 1));
}

// One application WebSocket. Everything that touches the stream runs on
// the connection's strand (`executor_`): the reading coroutine run(), the
// writer coroutine write_all() and the shutdown callbacks. send_*() and
// close() may be called from any thread; they only touch the queue under
// `mutex_` and start the writer on the strand.
template <typename NextLayer>
class AppWebSocket final : public WebSocketConnection,
                           public std::enable_shared_from_this<AppWebSocket<NextLayer>> {
public:
    AppWebSocket(NextLayer&& next, http::request<http::string_body> req, std::string path,
                 std::shared_ptr<WebSocketRoute> route, net::ip::address peer, bool tls, net::any_io_executor executor)
        : ws_(std::in_place, std::move(next)), req_(std::move(req)), path_(std::move(path)), query_(query_of(req_.target())),
          route_(std::move(route)), peer_(std::move(peer)), tls_(tls), executor_(std::move(executor)),
          writer_done_(std::in_place, executor_) {}

    std::uint64_t id() const noexcept override { return id_; }
    const http::request<http::string_body>& upgrade_request() const noexcept override { return req_; }
    net::ip::address peer() const noexcept override { return peer_; }
    bool tls() const noexcept override { return tls_; }
    std::string_view path() const noexcept override { return path_; }
    const QueryParams& query() const noexcept override { return query_; }
    net::any_io_executor executor() const noexcept override {
        std::lock_guard lock(mutex_);
        return executor_;  // empty once the connection has ended
    }
    std::size_t queued_bytes() const noexcept override { return queued_.load(std::memory_order_relaxed); }
    bool is_open() const noexcept override {
        return open_.load(std::memory_order_acquire) && !closing_.load(std::memory_order_acquire);
    }

    net::awaitable<void> async_wait_drained(std::size_t below) override {
        for (;;) {
            std::shared_ptr<net::steady_timer> wake;
            {
                std::lock_guard lock(mutex_);
                if (finished_) throw boost::system::system_error(net::error::operation_aborted);
                wake = std::make_shared<net::steady_timer>(executor_, net::steady_timer::time_point::max());
                if (queued_ <= below) break;
                drain_waiters_.push_back(wake);
            }
            boost::system::error_code ec;
            co_await wake->async_wait(net::redirect_error(net::use_awaitable, ec));
        }
    }

    bool send_text(std::string message) override { return enqueue(std::move(message), true); }
    bool send_binary(std::string message) override { return enqueue(std::move(message), false); }

    void close(websocket::close_code code, std::string reason) override {
        std::lock_guard lock(mutex_);
        if (finished_ || closing_) return;
        closing_ = true;
        if (reason.size() > 123) reason.resize(123);  // a close frame's payload is at most 125 bytes
        close_reason_ = websocket::close_reason(code, reason);
        start_writer_locked();
    }

    // Serves the connection from the handshake to the end; on the strand.
    net::awaitable<void> run(McpServerState& state) {
        const auto self = this->shared_from_this();
        const WebSocketConnectionPtr conn = self;  // what the handler callbacks get
        const auto& options = route_->definition.options;
        const auto& handler = route_->definition.handler;

        beast::get_lowest_layer(*ws_).expires_never();  // the websocket timeouts below take over
        websocket::stream_base::timeout timeouts{};
        timeouts.handshake_timeout = options.handshake_timeout;
        const bool idle_limit = options.idle_timeout.count() > 0;
        timeouts.idle_timeout = idle_limit ? std::chrono::steady_clock::duration(options.idle_timeout)
                                           : websocket::stream_base::none();
        timeouts.keep_alive_pings = idle_limit && options.keep_alive_pings;
        ws_->set_option(timeouts);
        ws_->read_message_max(options.max_message_bytes);

        // Force-close after the grace period; at the start of the drain a
        // polite close 1001 instead. Both run on this strand (see
        // ShutdownCoordinator::register_session).
        const std::size_t registration = state.shutdown.register_session(
            [self]() { self->hard_close(); }, executor_,
            [self]() {
                self->closed_by_shutdown_ = true;
                self->close(websocket::close_code::going_away, "server shutting down");
            });

        boost::system::error_code ec;
        co_await ws_->async_accept(req_, net::redirect_error(net::use_awaitable, ec));
        if (ec) {
            if (!is_benign_disconnect(ec)) std::cerr << "WebSocket handshake error: " << ec.message() << "\n";
            {
                std::lock_guard lock(mutex_);
                finished_ = true;
            }
            hard_close();
            state.shutdown.unregister_session(registration);
            release_io_objects();
            co_return;
        }
        {
            std::lock_guard lock(mutex_);
            open_ = true;
            if (closing_) start_writer_locked();  // close() came during the handshake
        }
        if (handler.on_open) {
            try {
                handler.on_open(conn);
            } catch (const std::exception& e) {
                std::cerr << "WebSocket on_open failed: " << e.what() << "\n";
                close(websocket::close_code::internal_error, {});
            }
        }

        beast::flat_buffer buffer;
        for (;;) {
            co_await ws_->async_read(buffer, net::redirect_error(net::use_awaitable, ec));
            if (ec) break;
            std::string message = beast::buffers_to_string(buffer.data());
            buffer.consume(buffer.size());
            if (!handler.on_message) continue;
            try {
                const bool is_text = ws_->got_text();
                co_await handler.on_message(conn, std::move(message), is_text);
            } catch (const std::exception& e) {
                std::cerr << "WebSocket on_message failed: " << e.what() << "\n";
                close(websocket::close_code::internal_error, {});
            }
        }

        // The connection is over: refuse further sends, stop the writer and
        // wait for it, so nothing touches the stream after on_close.
        bool writer_running = false;
        {
            std::lock_guard lock(mutex_);
            open_ = false;
            closing_ = true;
            finished_ = true;
            queue_.clear();
            queued_ = 0;
            writer_running = writing_;
            wake_drain_waiters_locked();  // they see finished_ and throw
        }
        hard_close();
        if (writer_running) {
            // write_all() cancels the timer when it ends. Both run on this
            // strand, so it cannot end between the check above and the wait.
            writer_done_->expires_at(net::steady_timer::time_point::max());
            boost::system::error_code wait_ec;
            co_await writer_done_->async_wait(net::redirect_error(net::use_awaitable, wait_ec));
        }
        // After our own close handshake the pending read ends as aborted.
        if (close_completed_ && ec == net::error::operation_aborted) ec = websocket::error::closed;
        if (closed_by_shutdown_ || (state.shutdown.is_shutting_down() && ec != websocket::error::closed)) {
            ec = net::error::operation_aborted;
        }
        if (handler.on_close) {
            try {
                handler.on_close(conn, ec);
            } catch (const std::exception& e) {
                std::cerr << "WebSocket on_close failed: " << e.what() << "\n";
            }
        }
        state.shutdown.unregister_session(registration);
        release_io_objects();
    }

    // On the strand, after the last use of the stream.
    void release_io_objects() {
        ws_.reset();
        writer_done_.reset();
        std::lock_guard lock(mutex_);
        executor_ = {};
    }

private:
    struct Outgoing {
        std::string data;
        bool text = true;
    };

    bool enqueue(std::string message, bool text) {
        {
            std::lock_guard lock(mutex_);
            if (!open_ || closing_) return false;
            if (queued_ + message.size() <= route_->definition.options.max_queued_bytes) {
                queued_ += message.size();
                queue_.push_back(Outgoing{std::move(message), text});
                start_writer_locked();
                return true;
            }
        }
        close(websocket::close_code::policy_error, "send queue full");
        return false;
    }

    // With mutex_ held. The writer runs on the strand; at most one at a time.
    void start_writer_locked() {
        if (writing_ || finished_ || !open_) return;
        writing_ = true;
        // post, not co_spawn directly: co_spawn runs the coroutine inline
        // when called on the strand, i.e. with mutex_ still held here.
        net::post(executor_, [self = this->shared_from_this(), executor = executor_]() {
            net::co_spawn(executor, write_all(self), net::detached);
        });
    }

    // Writes the queue one message at a time, then the close frame if
    // close() was called; ends when there is nothing left to do.
    static net::awaitable<void> write_all(std::shared_ptr<AppWebSocket> self) {
        for (;;) {
            Outgoing item;
            bool send_close = false;
            websocket::close_reason reason;
            {
                std::lock_guard lock(self->mutex_);
                if (self->finished_) {
                    self->writing_ = false;
                    break;
                }
                if (!self->queue_.empty()) {
                    item = std::move(self->queue_.front());
                    self->queue_.pop_front();
                } else if (self->closing_ && !self->close_sent_) {
                    self->close_sent_ = true;
                    send_close = true;
                    reason = self->close_reason_;
                } else {
                    self->writing_ = false;
                    break;
                }
            }
            boost::system::error_code ec;
            if (send_close) {
                co_await self->ws_->async_close(reason, net::redirect_error(net::use_awaitable, ec));
                if (!ec) self->close_completed_ = true;
            } else {
                self->ws_->text(item.text);
                co_await self->ws_->async_write(net::buffer(item.data), net::redirect_error(net::use_awaitable, ec));
                std::lock_guard lock(self->mutex_);
                if (!self->finished_) self->queued_ -= item.data.size();
                self->wake_drain_waiters_locked();
            }
            if (ec) {
                {
                    std::lock_guard lock(self->mutex_);
                    self->closing_ = true;
                    self->close_sent_ = true;
                    self->queue_.clear();
                    self->queued_ = 0;
                    self->writing_ = false;
                }
                self->hard_close();  // ends the read in run()
                break;
            }
        }
        self->writer_done_->cancel();
    }

    // With mutex_ held: async_wait_drained() callers re-check their condition.
    void wake_drain_waiters_locked() {
        for (auto& timer : drain_waiters_) timer->cancel();
        drain_waiters_.clear();
    }

    // On the strand.
    void hard_close() {
        if (!ws_) return;
        beast::error_code ec;
        beast::get_lowest_layer(*ws_).socket().cancel(ec);
        beast::get_lowest_layer(*ws_).socket().close(ec);
    }

    // Reset when the connection ends, so a WebSocketConnectionPtr the
    // application keeps (even past the io_context) holds no I/O objects.
    std::optional<websocket::stream<NextLayer>> ws_;
    const http::request<http::string_body> req_;
    const std::string path_;
    const QueryParams query_;
    const std::shared_ptr<WebSocketRoute> route_;
    const net::ip::address peer_;
    const bool tls_;
    // Reset (under mutex_) when the connection ends, like ws_: a strand
    // executor kept past its io_context would be destroyed after its service.
    net::any_io_executor executor_;
    const std::uint64_t id_ = next_connection_id.fetch_add(1, std::memory_order_relaxed);
    std::optional<net::steady_timer> writer_done_;
    bool closed_by_shutdown_ = false;  // strand only
    bool close_completed_ = false;     // strand only: our close handshake finished

    mutable std::mutex mutex_;  // guards the members below (the atomics are written under it too)
    std::deque<Outgoing> queue_;
    std::atomic<std::size_t> queued_{0};
    std::atomic<bool> open_{false};
    std::atomic<bool> closing_{false};
    bool close_sent_ = false;
    bool finished_ = false;
    bool writing_ = false;
    websocket::close_reason close_reason_;
    std::vector<std::shared_ptr<net::steady_timer>> drain_waiters_;
};

// Holds one of the route's max_connections slots for the connection's life.
struct ConnectionSlot {
    std::shared_ptr<WebSocketRoute> route;
    bool held = false;
    explicit ConnectionSlot(std::shared_ptr<WebSocketRoute> r) : route(std::move(r)) {
        const auto limit = route->definition.options.max_connections;
        held = route->open_connections.fetch_add(1) < limit || limit == 0;
        if (!held) route->open_connections.fetch_sub(1);
    }
    ~ConnectionSlot() {
        if (held) route->open_connections.fetch_sub(1);
    }
    ConnectionSlot(const ConnectionSlot&) = delete;
    ConnectionSlot& operator=(const ConnectionSlot&) = delete;
};

} // namespace

template <typename AsyncStream>
net::awaitable<bool> serve_app_websocket(AsyncStream& stream, http::request<http::string_body>& req,
                                         McpServerState& state, std::shared_ptr<WebSocketRoute> route,
                                         std::string_view path, const std::function<void()>& before_handoff) {
    const auto& def = route->definition;
    std::optional<HttpResponse> rejection;
    if (def.options.require_same_origin) {
        const auto origin = req.find(http::field::origin);
        if (origin != req.end() && !websocket_same_origin(origin->value(), req[http::field::host])) {
            rejection = text_response(req.version(), http::status::forbidden, "Cross-origin WebSocket not allowed", false);
        }
    }
    ConnectionSlot slot(route);
    if (!rejection && !slot.held) {
        rejection = text_response(req.version(), http::status::service_unavailable,
                                  "Server busy: too many WebSocket connections. Try again later.", false);
        rejection->set(http::field::retry_after, "60");
    }
    if (!rejection && def.handler.authorize) {
        const QueryParams query = query_of(req.target());
        try {
            rejection = co_await def.handler.authorize(HttpRouteRequest{
                .req = req, .peer = peer_address(stream), .tls = kIsTlsStream<AsyncStream>, .path = path,
                .subpath = {}, .query = query});
        } catch (const std::exception& e) {
            std::cerr << "WebSocket authorize failed: " << e.what() << "\n";
            rejection = text_response(req.version(), http::status::internal_server_error, "Internal error", false);
        }
    }
    if (rejection) {
        rejection->keep_alive(false);
        co_await send_response(stream, std::move(*rejection));
        co_return false;
    }

    std::string path_copy(path);  // `path` points into req, which moves below
    const auto peer = peer_address(stream);
    auto executor = co_await net::this_coro::executor;
    before_handoff();
    auto conn = std::make_shared<AppWebSocket<AsyncStream>>(std::move(stream), std::move(req), std::move(path_copy),
                                                            route, peer, kIsTlsStream<AsyncStream>, executor);
    try {
        co_await conn->run(state);
    } catch (const std::exception& e) {
        std::cerr << "WebSocket connection aborted: " << e.what() << "\n";
    }
    co_return true;
}

template net::awaitable<bool> serve_app_websocket(PlainHttpStream&, http::request<http::string_body>&, McpServerState&,
                                                  std::shared_ptr<WebSocketRoute>, std::string_view,
                                                  const std::function<void()>&);
template net::awaitable<bool> serve_app_websocket(TlsHttpStream&, http::request<http::string_body>&, McpServerState&,
                                                  std::shared_ptr<WebSocketRoute>, std::string_view,
                                                  const std::function<void()>&);

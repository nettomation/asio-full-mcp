// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/run_server.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/testing/test_env.hpp"

#include <atomic>
#include <memory>
#include <optional>
#include <chrono>
#include <csignal>
#include <future>
#include <initializer_list>
#include <mutex>
#include <thread>

// run_server.hpp: parse_server_options() (defaults, every flag, invalid
// values ignored as before), and run_server(ServerOptions): the checks that
// end it with exit code 1, a real start + SIGTERM stop, and the on_started /
// on_shutdown hooks.

namespace {

using asio_full_mcp::ServerOptions;

// parse_server_options() over an argv built from `args` (argv[0] added).
ServerOptions parse(std::initializer_list<const char*> args) {
    std::vector<std::string> storage{"server"};
    for (const char* a : args) storage.emplace_back(a);
    std::vector<char*> argv;
    for (auto& s : storage) argv.push_back(s.data());
    argv.push_back(nullptr);
    return asio_full_mcp::parse_server_options(static_cast<int>(storage.size()), argv.data());
}

bool same_options(const ServerOptions& a, const ServerOptions& b) {
    return a.stdio == b.stdio && a.stateless == b.stateless && a.threads == b.threads && a.port == b.port &&
           a.bind_address == b.bind_address && a.cert_file == b.cert_file && a.key_file == b.key_file &&
           a.client_ca_file == b.client_ca_file;
}

unsigned short unused_port() {
    net::io_context ioc;
    tcp::acceptor acceptor(ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0});
    return acceptor.local_endpoint().port();
}

// One HTTP/1.1 request on a fresh connection (Host: `host`); the status
// line of the answer, or "" when nobody listens.
std::string status_line(unsigned short port, const std::string& target, const std::string& host = "127.0.0.1") {
    try {
        net::io_context ioc;
        tcp::socket socket(ioc);
        socket.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), port});
        const std::string req = "GET " + target + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
        net::write(socket, net::buffer(req));
        std::string response;
        boost::system::error_code ec;
        net::read_until(socket, net::dynamic_buffer(response), "\r\n", ec);
        if (ec) return "";
        return response.substr(0, response.find("\r\n"));
    } catch (const std::exception&) {
        return "";
    }
}

// Starts run_server(options) on an unused loopback port, waits until it
// answers, sends GET /no-such-page once per entry of `hosts` (as the Host
// header), then stops it with SIGTERM. The status lines, in order; empty
// when the server did not come up or did not stop cleanly.
std::vector<std::string> statuses_for_hosts(ServerOptions options, const std::vector<std::string>& hosts) {
    options.port = unused_port();
    options.bind_address = "127.0.0.1";
    options.threads = 1;
    auto result = std::async(std::launch::async, [options] {
        try {
            return asio_full_mcp::run_server(options);
        } catch (const std::exception&) {
            return -1;
        }
    });
    std::string first;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (first.empty() && std::chrono::steady_clock::now() < deadline &&
           result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        first = status_line(options.port, "/no-such-page");
        if (first.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::vector<std::string> statuses;
    if (!first.empty()) {
        for (const auto& host : hosts) statuses.push_back(status_line(options.port, "/no-such-page", host));
    }
    if (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) std::raise(SIGTERM);
    const bool stopped = result.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    if (!stopped || result.get() != 0) return {};
    return statuses;
}

} // namespace

TEST_CASE("ServerOptions: defaults are those of a server started without flags") {
    const ServerOptions defaults;
    REQUIRE_FALSE(defaults.stdio);
    REQUIRE_FALSE(defaults.stateless);
    REQUIRE_EQ(defaults.threads, std::max(1u, std::thread::hardware_concurrency()));
    REQUIRE_EQ(defaults.port, static_cast<unsigned short>(8080));
    REQUIRE_EQ(defaults.bind_address, std::string("0.0.0.0"));
    REQUIRE(defaults.cert_file.empty());
    REQUIRE(defaults.key_file.empty());
    REQUIRE(defaults.client_ca_file.empty());
    REQUIRE(!defaults.dns_rebinding_protection.has_value());  // the environment decides
    REQUIRE(defaults.allowed_hosts.empty());

    REQUIRE(same_options(parse({}), defaults));
}

TEST_CASE("ServerOptions: every flag sets its field") {
    const ServerOptions o = parse({"--stdio", "--stateless", "--threads", "3", "--port", "18443", "--bind",
                                   "127.0.0.1", "--cert", "c.pem", "--key", "k.pem", "--client-ca", "ca.pem"});
    REQUIRE(o.stdio);
    REQUIRE(o.stateless);
    REQUIRE_EQ(o.threads, 3u);
    REQUIRE_EQ(o.port, static_cast<unsigned short>(18443));
    REQUIRE_EQ(o.bind_address, std::string("127.0.0.1"));
    REQUIRE_EQ(o.cert_file, std::string("c.pem"));
    REQUIRE_EQ(o.key_file, std::string("k.pem"));
    REQUIRE_EQ(o.client_ca_file, std::string("ca.pem"));

    // One at a time: each flag touches only its own field.
    ServerOptions expected;
    expected.stdio = true;
    REQUIRE(same_options(parse({"--stdio"}), expected));
    expected = ServerOptions{};
    expected.stateless = true;
    REQUIRE(same_options(parse({"--stateless"}), expected));
    expected = ServerOptions{};
    expected.threads = 1;
    REQUIRE(same_options(parse({"--threads", "1"}), expected));
    expected = ServerOptions{};
    expected.port = 65535;
    REQUIRE(same_options(parse({"--port", "65535"}), expected));
    expected = ServerOptions{};
    expected.bind_address = "::1";
    REQUIRE(same_options(parse({"--bind", "::1"}), expected));
    expected = ServerOptions{};
    expected.cert_file = "server.pem";
    REQUIRE(same_options(parse({"--cert", "server.pem"}), expected));
    expected = ServerOptions{};
    expected.key_file = "server-key.pem";
    REQUIRE(same_options(parse({"--key", "server-key.pem"}), expected));
    expected = ServerOptions{};
    expected.client_ca_file = "clients.pem";
    REQUIRE(same_options(parse({"--client-ca", "clients.pem"}), expected));
}

TEST_CASE("ServerOptions: invalid numbers, missing values and unknown flags are ignored") {
    const ServerOptions defaults;
    // Ports outside 1..65535 and non-numbers keep the default.
    for (const char* bad : {"0", "65536", "-1", "abc", ""}) {
        REQUIRE_EQ(parse({"--port", bad}).port, defaults.port);
    }
    // Thread counts below 1 and non-numbers keep the default.
    for (const char* bad : {"0", "-4", "many"}) {
        REQUIRE_EQ(parse({"--threads", bad}).threads, defaults.threads);
    }
    // A value flag as the last argument has no value: ignored.
    for (const char* flag : {"--threads", "--port", "--bind", "--cert", "--key", "--client-ca"}) {
        REQUIRE(same_options(parse({flag}), defaults));
    }
    // Unknown arguments (also --help, there is none) are skipped.
    REQUIRE(same_options(parse({"--help", "--verbose", "x"}), defaults));
    ServerOptions port_only;
    port_only.port = 9000;
    REQUIRE(same_options(parse({"--unknown", "--port", "9000", "extra"}), port_only));
}

TEST_CASE("ServerOptions: the last occurrence of a flag wins") {
    REQUIRE_EQ(parse({"--port", "1000", "--port", "2000"}).port, static_cast<unsigned short>(2000));
    REQUIRE_EQ(parse({"--bind", "127.0.0.1", "--bind", "::"}).bind_address, std::string("::"));
    // An invalid later value leaves the earlier valid one.
    REQUIRE_EQ(parse({"--port", "1000", "--port", "0"}).port, static_cast<unsigned short>(1000));
}

TEST_CASE("run_server(ServerOptions): invalid combinations end with exit code 1") {
    ServerOptions cert_only;
    cert_only.cert_file = "server.pem";
    REQUIRE_EQ(asio_full_mcp::run_server(cert_only), 1);

    ServerOptions key_only;
    key_only.key_file = "server-key.pem";
    REQUIRE_EQ(asio_full_mcp::run_server(key_only), 1);

    ServerOptions bad_bind;
    bad_bind.bind_address = "not-an-address";
    REQUIRE_EQ(asio_full_mcp::run_server(bad_bind), 1);

    ServerOptions missing_files;
    missing_files.cert_file = "/nonexistent/server.pem";
    missing_files.key_file = "/nonexistent/server-key.pem";
    REQUIRE_EQ(asio_full_mcp::run_server(missing_files), 1);

    // The command-line path does the same checks.
    std::string a0 = "server", a1 = "--cert", a2 = "server.pem";
    char* argv[] = {a0.data(), a1.data(), a2.data(), nullptr};
    REQUIRE_EQ(asio_full_mcp::run_server(3, argv), 1);
}

TEST_CASE("run_server(ServerOptions): serves HTTP on the given address and stops on SIGTERM") {
    ServerOptions options;
    options.port = unused_port();
    options.bind_address = "127.0.0.1";
    options.threads = 2;

    auto result = std::async(std::launch::async, [options] {
        try {
            return asio_full_mcp::run_server(options);
        } catch (const std::exception&) {
            return -1;  // e.g. the port was taken meanwhile
        }
    });

    // The signal handler is installed before the acceptor opens, so a
    // server that answers is ready for SIGTERM.
    std::string status;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (status.empty() && std::chrono::steady_clock::now() < deadline &&
           result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        status = status_line(options.port, "/no-such-page");
        if (status.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // Stop it before checking anything, so a failed check can't leave the
    // server running (the future's destructor would wait for it).
    if (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) std::raise(SIGTERM);
    const bool stopped = result.wait_for(std::chrono::seconds(10)) == std::future_status::ready;

    REQUIRE_EQ(status, std::string("HTTP/1.1 404 Not Found"));
    REQUIRE(stopped);
    REQUIRE_EQ(result.get(), 0);
    // Stopped: nothing listens on the port any more.
    REQUIRE_EQ(status_line(options.port, "/"), std::string(""));
}

TEST_CASE("run_server(ServerOptions): DNS-rebinding protection from ServerOptions and the environment") {
    const std::string kNotFound = "HTTP/1.1 404 Not Found", kForbidden = "HTTP/1.1 403 Forbidden";
    asio_full_mcp::testing::unset_env("MCP_ALLOWED_HOSTS");
    asio_full_mcp::testing::unset_env("MCP_DNS_REBINDING_PROTECTION");

    // Default: on, loopback names only.
    REQUIRE(statuses_for_hosts(ServerOptions{}, {"localhost:1", "[::1]", "evil.example"}) ==
            std::vector<std::string>({kNotFound, kNotFound, kForbidden}));

    // MCP_ALLOWED_HOSTS and ServerOptions::allowed_hosts both apply.
    asio_full_mcp::testing::set_env("MCP_ALLOWED_HOSTS", "env.example.test");
    ServerOptions with_hosts;
    with_hosts.allowed_hosts = {"code.example.test"};
    REQUIRE(statuses_for_hosts(with_hosts, {"env.example.test", "CODE.example.test:8443", "evil.example"}) ==
            std::vector<std::string>({kNotFound, kNotFound, kForbidden}));
    asio_full_mcp::testing::unset_env("MCP_ALLOWED_HOSTS");

    // MCP_DNS_REBINDING_PROTECTION=0 turns it off ...
    asio_full_mcp::testing::set_env("MCP_DNS_REBINDING_PROTECTION", "0");
    REQUIRE(statuses_for_hosts(ServerOptions{}, {"evil.example"}) == std::vector<std::string>({kNotFound}));
    // ... unless the application set the field: code wins over the environment.
    ServerOptions forced_on;
    forced_on.dns_rebinding_protection = true;
    REQUIRE(statuses_for_hosts(forced_on, {"evil.example"}) == std::vector<std::string>({kForbidden}));
    asio_full_mcp::testing::unset_env("MCP_DNS_REBINDING_PROTECTION");

    ServerOptions off;
    off.dns_rebinding_protection = false;
    REQUIRE(statuses_for_hosts(off, {"evil.example"}) == std::vector<std::string>({kNotFound}));
}

// Starts run_server(options) on an unused port, waits until it answers,
// raises SIGTERM and waits (up to 20 s) for it to return. The exit code, or
// -2 when it did not stop.
static int run_until_sigterm(ServerOptions options) {
    options.port = unused_port();
    options.bind_address = "127.0.0.1";
    options.threads = 2;
    auto result = std::async(std::launch::async, [options] {
        try {
            return asio_full_mcp::run_server(options);
        } catch (const std::exception&) {
            return -1;
        }
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (status_line(options.port, "/").empty() && std::chrono::steady_clock::now() < deadline &&
           result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) std::raise(SIGTERM);
    if (result.wait_for(std::chrono::seconds(20)) != std::future_status::ready) return -2;
    return result.get();
}

TEST_CASE("run_server: on_started after the listener is bound, on_shutdown before the drain") {
    std::mutex mutex;
    std::vector<std::string> events;
    auto record = [&](std::string e) {
        std::lock_guard lock(mutex);
        events.push_back(std::move(e));
    };
    McpServerState* seen_state = nullptr;
    ServerOptions options;
    options.on_started = [&](McpServerState& state, net::any_io_executor executor) {
        seen_state = &state;
        // The listener is bound already: a connection is accepted by the kernel.
        net::io_context probe;
        tcp::socket socket(probe);
        boost::system::error_code ec;
        socket.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), options.port}, ec);
        record(ec ? "started, not listening" : "started, listening");
        // The executor runs work once the server runs.
        net::post(executor, [&] { record("posted work ran"); });
    };
    options.on_shutdown = [&](McpServerState& state) -> net::awaitable<void> {
        record(state.shutdown.is_shutting_down() ? "hook: draining already" : "hook: connections still served");
        net::steady_timer timer(co_await net::this_coro::executor, std::chrono::milliseconds(200));
        co_await timer.async_wait(net::use_awaitable);
        record(state.shutdown.is_shutting_down() ? "hook end: draining already" : "hook end");
    };
    // run_until_sigterm picks the port; on_started needs it too.
    options.port = unused_port();
    options.bind_address = "127.0.0.1";
    options.threads = 2;
    auto result = std::async(std::launch::async, [&options] { return asio_full_mcp::run_server(options); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (status_line(options.port, "/").empty() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::raise(SIGTERM);
    REQUIRE(result.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
    REQUIRE_EQ(result.get(), 0);
    REQUIRE(events == std::vector<std::string>({"started, listening", "posted work ran",
                                                "hook: connections still served", "hook end"}));
    REQUIRE(seen_state != nullptr);
}

TEST_CASE("run_server: an on_shutdown hook that never ends is cut off by the grace period") {
    ServerOptions options;
    options.on_shutdown = [](McpServerState&) -> net::awaitable<void> {
        net::steady_timer timer(co_await net::this_coro::executor, std::chrono::hours(1));
        co_await timer.async_wait(net::use_awaitable);
    };
    const auto started = std::chrono::steady_clock::now();
    REQUIRE_EQ(run_until_sigterm(options), 0);
    const auto took = std::chrono::steady_clock::now() - started;
    // The default grace period is 5 s (neither shutdown_grace nor
    // MCP_SHUTDOWN_GRACE_MS set).
    REQUIRE(!options.shutdown_grace.has_value());
    REQUIRE(took >= std::chrono::seconds(5));
    REQUIRE(took < std::chrono::seconds(12));
}

// Runs a server whose on_shutdown hook takes 600 ms and reports whether the
// hook completed before run_server() returned.
static bool slow_hook_completes(std::optional<std::chrono::milliseconds> grace) {
    auto finished = std::make_shared<std::atomic<bool>>(false);
    ServerOptions options;
    options.shutdown_grace = grace;
    options.on_shutdown = [finished](McpServerState&) -> net::awaitable<void> {
        net::steady_timer timer(co_await net::this_coro::executor, std::chrono::milliseconds(600));
        co_await timer.async_wait(net::use_awaitable);
        finished->store(true);
    };
    REQUIRE_EQ(run_until_sigterm(options), 0);
    return finished->load();
}

TEST_CASE("run_server: shutdown_grace bounds the on_shutdown hook") {
    asio_full_mcp::testing::unset_env("MCP_SHUTDOWN_GRACE_MS");
    REQUIRE(slow_hook_completes(std::chrono::milliseconds(1500)));
    REQUIRE(!slow_hook_completes(std::chrono::milliseconds(200)));
}

TEST_CASE("run_server: MCP_SHUTDOWN_GRACE_MS when shutdown_grace is unset; the option wins") {
    asio_full_mcp::testing::set_env("MCP_SHUTDOWN_GRACE_MS", "200");
    const bool env_short = slow_hook_completes(std::nullopt);
    const bool option_wins = slow_hook_completes(std::chrono::milliseconds(1500));
    asio_full_mcp::testing::set_env("MCP_SHUTDOWN_GRACE_MS", "1500");
    const bool env_long_enough = slow_hook_completes(std::nullopt);
    asio_full_mcp::testing::unset_env("MCP_SHUTDOWN_GRACE_MS");
    REQUIRE(!env_short);
    REQUIRE(option_wins);
    REQUIRE(env_long_enough);
}

TEST_CASE("run_server: a negative shutdown_grace returns 1") {
    ServerOptions options;
    options.port = unused_port();
    options.bind_address = "127.0.0.1";
    options.shutdown_grace = std::chrono::milliseconds(-1);
    REQUIRE_EQ(asio_full_mcp::run_server(options), 1);
}

TEST_CASE("run_server: a throwing on_shutdown still drains; a throwing on_started returns 1") {
    ServerOptions options;
    options.on_shutdown = [](McpServerState&) -> net::awaitable<void> {
        const bool fail = true;
        if (fail) throw std::runtime_error("hook failed");
        co_return;
    };
    REQUIRE_EQ(run_until_sigterm(options), 0);

    ServerOptions failing;
    failing.port = unused_port();
    failing.bind_address = "127.0.0.1";
    failing.on_started = [](McpServerState&, net::any_io_executor) { throw std::runtime_error("no device"); };
    REQUIRE_EQ(asio_full_mcp::run_server(failing), 1);
}

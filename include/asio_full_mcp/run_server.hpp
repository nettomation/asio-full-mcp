// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// ============================================================================
// Entry point of the library. Every application has its own main(); the
// simplest one is
//
//   int main(int argc, char* argv[]) { return asio_full_mcp::run_server(argc, argv); }
//
// run_server() builds the server from the registered plugins and runs it
// until stdin closes (stdio) or SIGINT/SIGTERM (HTTP). It returns the
// process exit code.
//
// An application that configures the server in code instead of (or on top
// of) the command line fills ServerOptions itself:
//
//   asio_full_mcp::ServerOptions options = asio_full_mcp::parse_server_options(argc, argv);
//   options.port = 9000;
//   options.bind_address = "127.0.0.1";
//   return asio_full_mcp::run_server(options);
//
// Everything else (limits, OAuth, WebSocket on/off, stats, ...) is read from
// environment variables where it is used (docs/configuration.md).
// ============================================================================

struct McpServerState;

namespace asio_full_mcp {

// How run_server() runs the server: one field per command-line flag (plus
// the DNS-rebinding fields at the end, which have none). The defaults are
// those of a server started without flags.
struct ServerOptions {
    bool stdio = false;                     // --stdio: stdio transport instead of HTTP
    bool stateless = false;                 // --stateless: no Mcp-Session-Id tracking (HTTP)
    // --threads <n>: io_context worker threads (0 counts as the default:
    // one per CPU core).
    unsigned int threads = std::max(1u, std::thread::hardware_concurrency());
    unsigned short port = 8080;             // --port <n>: HTTP/HTTPS port
    std::string bind_address = "0.0.0.0";   // --bind <ip>: listen address
    std::string cert_file = {};             // --cert <path>: PEM certificate chain; TLS when set
    std::string key_file = {};              // --key <path>: PEM private key (with cert_file)
    std::string client_ca_file = {};        // --client-ca <path>: require client certificates

    // No command-line flags for these two: set them in code, or use the
    // environment variables named here.
    //
    // DNS-rebinding protection of the HTTP transport (Host/Origin checks,
    // asio_full_mcp/host_validation.hpp). Unset: MCP_DNS_REBINDING_PROTECTION
    // decides (0/false/off turn it off; on when unset). Set: this value wins
    // over the environment.
    std::optional<bool> dns_rebinding_protection = std::nullopt;
    // Hosts accepted in Host/Origin besides localhost, 127.0.0.1 and ::1
    // (always allowed). Added to the comma-separated MCP_ALLOWED_HOSTS:
    // both lists apply. Entries like "mcp.example.com" (a port or IPv6
    // brackets are accepted and dropped).
    std::vector<std::string> allowed_hosts = {};

    // Lifecycle hooks for application code that runs next to the
    // connections (timers, device polling, long-running coroutines).
    //
    // Called once after the plugins are applied and the listener is bound
    // (or the stdio transport started), on the thread that called
    // run_server(), before the worker threads run. `executor` belongs to the
    // server's io_context: co_spawn or post work there. An exception makes
    // run_server() return 1.
    std::function<void(McpServerState& state, boost::asio::any_io_executor executor)> on_started = {};
    // co_spawned on SIGINT/SIGTERM after the listener stopped accepting, while
    // open connections are still served (e.g. to tell clients or switch
    // devices off); the drain of the connections starts when it completes.
    // Bounded by the grace period (shutdown_grace): if it has not completed
    // by then the remaining connections are force-closed as without the hook.
    // Not called when the stdio transport ends because stdin closed.
    std::function<boost::asio::awaitable<void>(McpServerState& state)> on_shutdown = {};

    // Grace period of the graceful termination on SIGINT/SIGTERM, counted
    // from the signal: it covers the on_shutdown hook AND the drain of the
    // open connections after it (one budget, not one each). Connections still
    // open at its end are force-closed; the io_context then gets at most 2 s
    // more to stop. Unset: MCP_SHUTDOWN_GRACE_MS decides (a whole number
    // >= 0; unset or invalid = 5000). Set: this value wins over the
    // environment; a negative value makes run_server() return 1. No upper
    // bound. 0 = force-close at once (the hook is started but not awaited).
    std::optional<std::chrono::milliseconds> shutdown_grace = std::nullopt;
};

// Reads the flags above from the command line. Unknown arguments, a flag
// without its value and invalid numbers (--port outside 1..65535,
// --threads < 1) are ignored and leave the default; the last occurrence of a
// flag wins. Never fails: run_server() checks the combination.
ServerOptions parse_server_options(int argc, char* argv[]);

// Runs the server with `options`. Returns 1 (with a message on stderr)
// when only one of cert_file/key_file is set, bind_address is not an IP
// address, shutdown_grace is negative or TLS can't be initialised;
// otherwise 0 after a clean stop.
int run_server(const ServerOptions& options);

// The simple path: run_server(parse_server_options(argc, argv)).
int run_server(int argc, char* argv[]);

} // namespace asio_full_mcp

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/run_server.hpp"
#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/env.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/static_files.hpp"
#include "host_validation.hpp"
#include "stats_routes.hpp"
#include "transport/stdio_transport.hpp"
#include "transport/http_transport.hpp"

// ============================================================================
// run_server(): the whole server lifecycle (transports, signal handling,
// graceful drain); parse_server_options() reads the command line into
// ServerOptions. Each application's main() calls one of the run_server()
// overloads (include/asio_full_mcp/run_server.hpp).
// ============================================================================

namespace asio_full_mcp {

ServerOptions parse_server_options(int argc, char* argv[]) {
    ServerOptions options;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--stdio") {
            options.stdio = true;
        } else if (arg == "--stateless") {
            options.stateless = true;
        } else if (arg == "--threads" && i + 1 < argc) {
            int parsed = std::atoi(argv[++i]);
            if (parsed > 0) options.threads = static_cast<unsigned int>(parsed);
        } else if (arg == "--port" && i + 1 < argc) {
            int parsed = std::atoi(argv[++i]);
            if (parsed > 0 && parsed <= 65535) options.port = static_cast<unsigned short>(parsed);
        } else if (arg == "--bind" && i + 1 < argc) {
            options.bind_address = argv[++i];
        } else if (arg == "--cert" && i + 1 < argc) {
            options.cert_file = argv[++i];
        } else if (arg == "--key" && i + 1 < argc) {
            options.key_file = argv[++i];
        } else if (arg == "--client-ca" && i + 1 < argc) {
            options.client_ca_file = argv[++i];
        }
    }
    return options;
}

int run_server(int argc, char* argv[]) { return run_server(parse_server_options(argc, argv)); }

int run_server(const ServerOptions& options) {
    const bool use_stdio = options.stdio;
    const bool stateless_http = options.stateless;
    const unsigned int num_threads = options.threads > 0 ? options.threads : ServerOptions{}.threads;
    const unsigned short port = options.port;
    const std::string& bind_address = options.bind_address;
    const std::string& cert_file = options.cert_file;
    const std::string& key_file = options.key_file;
    const std::string& client_ca_file = options.client_ca_file;

    if (options.shutdown_grace && options.shutdown_grace->count() < 0) {
        std::cerr << "Error: shutdown_grace must not be negative.\n";
        return 1;
    }
    // ServerOptions::shutdown_grace, else MCP_SHUTDOWN_GRACE_MS, else 5 s.
    const std::chrono::milliseconds grace_period = options.shutdown_grace.value_or(
        std::chrono::milliseconds(env_long("MCP_SHUTDOWN_GRACE_MS", 5000, 0)));

    if (cert_file.empty() != key_file.empty()) {
        std::cerr << "Error: Both --cert and --key must be provided to enable TLS.\n";
        return 1;
    }

    boost::system::error_code addr_ec;
    const net::ip::address listen_address = net::ip::make_address(bind_address, addr_ec);
    if (addr_ec) {
        std::cerr << "Error: invalid --bind address '" << bind_address << "': " << addr_ec.message() << "\n";
        return 1;
    }

    bool tls_enabled = !cert_file.empty();
    std::optional<ssl::context> ssl_ctx;
    if (tls_enabled) {
        try {
            ssl_ctx.emplace(create_server_ssl_context(cert_file, key_file, client_ca_file));
        } catch (const std::exception& e) {
            std::cerr << "TLS initialization failed: " << e.what() << "\n";
            return 1;
        }
    }

    auto state = build_default_server(num_threads, tls_enabled, !stateless_http);
    // MCP_STATIC_DIR: a folder served over HTTP (static_files.hpp). Mounted
    // after the plugins; a plugin route at the same path is replaced.
    if (!use_stdio) {
        try {
            if (const auto static_dir = static_dir_config_from_env()) {
                register_static_dir(state->http_routes, static_dir->route_path, static_dir->dir,
                                    static_file_options_from_env());
                std::cout << "Serving static files at " << static_dir->route_path << " from MCP_STATIC_DIR\n";
            }
        } catch (const std::exception& e) {
            std::cerr << "Error: " << e.what() << "\n";
            return 1;
        }
    }
    const auto host_check = host_validation::resolve_host_validation(
        options.dns_rebinding_protection, options.allowed_hosts,
        std::getenv("MCP_DNS_REBINDING_PROTECTION"), std::getenv("MCP_ALLOWED_HOSTS"));
    state->host_validation = host_check.config;
    net::io_context ioc{static_cast<int>(num_threads)};
    std::optional<tcp::acceptor> acceptor;

    net::signal_set signals(ioc, SIGINT, SIGTERM);
    net::steady_timer drain_timer(ioc);
    // The drain poll (below) and the stats tick re-arm their timer with a
    // copy of themselves. They live here, for the whole run, and capture
    // themselves by reference: a std::function holding a shared_ptr to
    // itself is a reference cycle that is never freed (LeakSanitizer).
    std::function<void(const boost::system::error_code&)> drain_poll;
    std::function<void(const boost::system::error_code&)> stats_tick;

    // Graceful shutdown, step 2 (after the application's on_shutdown hook):
    // stop the connections and drain them until `deadline`.
    std::function<void(std::chrono::steady_clock::time_point)> begin_drain;
    std::atomic<bool> drain_started{false};
    net::steady_timer hook_timer(ioc);

    signals.async_wait([&](const boost::system::error_code& ec, int sig_num) {
        if (ec) return;
        std::cerr << "\nReceived signal " << sig_num << ", initiating graceful shutdown...\n";
        // The on_shutdown hook and the drain poll (below) share this one
        // budget: at the deadline the remaining connections are force-closed.
        const auto deadline = std::chrono::steady_clock::now() + grace_period;
        if (!options.on_shutdown) {
            begin_drain(deadline);
            return;
        }
        // Stop accepting, run the hook while connections are still served,
        // then drain (or at the deadline, whichever comes first).
        if (acceptor && acceptor->is_open()) {
            boost::system::error_code acc_ec;
            acceptor->cancel(acc_ec);
            acceptor->close(acc_ec);
        }
        auto drain_once = [&begin_drain, &drain_started, deadline]() {
            if (!drain_started.exchange(true)) begin_drain(deadline);
        };
        hook_timer.expires_at(deadline);
        hook_timer.async_wait([drain_once](const boost::system::error_code& timer_ec) {
            if (timer_ec) return;
            std::cerr << "on_shutdown hook still running at the end of the grace period\n";
            drain_once();
        });
        net::co_spawn(ioc, options.on_shutdown(*state), [drain_once](std::exception_ptr e) {
            if (e) {
                try {
                    std::rethrow_exception(e);
                } catch (const std::exception& ex) {
                    std::cerr << "on_shutdown hook failed: " << ex.what() << "\n";
                } catch (...) {
                    std::cerr << "on_shutdown hook failed\n";
                }
            }
            drain_once();
        });
    });

    begin_drain = [&](std::chrono::steady_clock::time_point deadline) {
        state->shutdown.initiate_shutdown();
        // Wake SSE notification streams parked on their channel (see close_all()).
        state->notifications.close_all();

        if (acceptor && acceptor->is_open()) {
            boost::system::error_code acc_ec;
            acceptor->cancel(acc_ec);
            acceptor->close(acc_ec);
        }

        // Poll until every connection has drained, up to the grace period; then
        // force-close what is left. Exits as soon as the server is idle instead
        // of always sleeping the full grace period.
        // static: the poll lambda outlives this handler's stack frame, so these
        // must not be captured by reference from it.
        static constexpr auto kPollInterval = std::chrono::milliseconds(100);
        static constexpr auto kForceStopDelay = std::chrono::seconds(2);
        drain_poll = [&ioc, &drain_timer, &state, &drain_poll, deadline](const boost::system::error_code& timer_ec) {
            if (timer_ec) return;
            if (state->shutdown.active_count() == 0) {
                ioc.stop();
                return;
            }
            if (std::chrono::steady_clock::now() < deadline) {
                drain_timer.expires_after(kPollInterval);
                drain_timer.async_wait(drain_poll);
                return;
            }
            std::cerr << "Grace period expired with "
                      << state->shutdown.active_count()
                      << " active connection(s); closing remaining sockets...\n";
            state->shutdown.force_close_remaining();
            // Backstop: never hang on a coroutine that ignores its closed socket.
            drain_timer.expires_after(kForceStopDelay);
            drain_timer.async_wait([&ioc](const boost::system::error_code& stop_ec) {
                if (!stop_ec) ioc.stop();
            });
        };
        drain_timer.expires_after(std::chrono::milliseconds(0));
        drain_timer.async_wait(drain_poll);
    };

    if (use_stdio) {
        std::cerr << "Non-blocking MCP server running in stdio mode ("
                  << num_threads << " worker thread(s))\n";
        // The process ends with its input: once the peer closes stdin and the
        // last responses are written, stop (the signal wait alone would keep
        // the io_context running forever).
        net::co_spawn(ioc, run_stdio_loop(*state), [&ioc](std::exception_ptr) { ioc.stop(); });
    } else {
        acceptor.emplace(ioc, tcp::endpoint{listen_address, port});
        std::cout << "Non-blocking " << (tls_enabled ? "HTTPS/TLS" : "HTTP")
                  << " chunked-SSE MCP server listening on "
                  << (tls_enabled ? "https" : "http") << "://"
                  << (listen_address.is_v6() ? "[" + bind_address + "]" : bind_address)
                  << ":" << port << "/mcp"
                  << " (Mcp-Session-Id: " << (state->session_tracking_enabled ? "enabled" : "stateless")
                  << ", " << num_threads << " worker thread(s))\n";
        // Which Host/Origin values are accepted (not in stdio mode: no HTTP).
        for (const auto& warning : host_check.warnings) std::cerr << "Warning: " << warning << "\n";
        std::cout << host_validation::describe(host_check) << "\n";
        if (host_check.config.enabled && host_check.config.allowed_hosts.empty() && !listen_address.is_loopback()) {
            std::cerr << "Warning: listening on " << bind_address
                      << " but only localhost is allowed; set MCP_ALLOWED_HOSTS\n";
        }
        net::co_spawn(
            ioc,
            listen_loop(*acceptor, *state, ssl_ctx ? &(*ssl_ctx) : nullptr),
            net::detached
        );
    }

    if (options.on_started) {
        try {
            options.on_started(*state, ioc.get_executor());
        } catch (const std::exception& e) {
            std::cerr << "Error: on_started hook failed: " << e.what() << "\n";
            return 1;
        }
    }

    // Usage numbers in the server log every MCP_STATS_LOG_MINUTES (default
    // 60): the record that survives restarts (stats_routes.hpp). Not in stdio
    // mode, where stdout is the protocol channel.
    net::steady_timer stats_timer(ioc);
    if (const auto interval = stats_log_interval(); !use_stdio && interval.count() > 0) {
        stats_tick = [&stats_timer, &state, &stats_tick, interval](const boost::system::error_code& ec) {
            if (ec) return;
            std::cout << stats_log_line(*state) << std::endl;
            stats_timer.expires_after(interval);
            stats_timer.async_wait(stats_tick);
        };
        stats_timer.expires_after(interval);
        stats_timer.async_wait(stats_tick);
    }

    std::vector<std::jthread> workers;
    workers.reserve(num_threads > 0 ? num_threads - 1 : 0);
    for (unsigned int i = 1; i < num_threads; ++i) {
        workers.emplace_back([&ioc]() { ioc.run(); });
    }

    ioc.run();
    drain_timer.cancel();
    hook_timer.cancel();
    stats_timer.cancel();
    workers.clear();

    std::cerr << "MCP server shut down cleanly.\n";
    return 0;
}

} // namespace asio_full_mcp

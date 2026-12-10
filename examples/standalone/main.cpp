// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

// The server's own main(): the hello plugin registers itself
// (REGISTER_MCP_PLUGIN in hello_plugin.cpp); the server's identity is the
// application's, so it is set here before the server starts.
#include <asio_full_mcp/run_server.hpp>
#include <asio_full_mcp/server_identity.hpp>

int main(int argc, char* argv[]) {
    // How the server introduces itself (initialize -> serverInfo).
    asio_full_mcp::set_server_identity({.name = "hello-server", .version = "0.1.0", .title = "Hello example"});

    // Command-line flags (--stdio, --port, --bind, --cert, --key, ...). To
    // configure the server in code instead, fill asio_full_mcp::ServerOptions
    // (e.g. from parse_server_options(argc, argv)) and call run_server(options).
    return asio_full_mcp::run_server(argc, argv);
}

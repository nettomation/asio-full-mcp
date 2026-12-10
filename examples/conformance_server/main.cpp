// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

// The conformance server's own main(): the "conformance" fixture plugin
// (plugins/ next to this file) registers the tools, resources and prompts
// the official MCP conformance suite calls by name. A test fixture for CI
// and local runs, not a server to deploy. run_server() parses the
// command-line flags (e.g. --port 18610 --bind 127.0.0.1).
#include "asio_full_mcp/run_server.hpp"
#include "asio_full_mcp/server_identity.hpp"

int main(int argc, char* argv[]) {
    asio_full_mcp::set_server_identity({.name = "mcp-conformance-server", .version = "1.0.0"});
    return asio_full_mcp::run_server(argc, argv);
}

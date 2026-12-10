// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

// The example server's own main(): the demo plugins (plugins/ next to this file)
// register themselves (REGISTER_MCP_PLUGIN) and the library default
// identity is reported. run_server() parses the command-line flags.
#include "asio_full_mcp/run_server.hpp"

int main(int argc, char* argv[]) { return asio_full_mcp::run_server(argc, argv); }

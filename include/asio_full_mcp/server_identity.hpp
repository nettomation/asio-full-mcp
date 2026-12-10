// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "asio_full_mcp/version.hpp"

// ============================================================================
// Server identity: what the server reports as "serverInfo" (initialize,
// server/discover and _meta["io.modelcontextprotocol/serverInfo"] of
// 2026-07-28 results).
//
// Who decides, highest first:
//   1. the application: asio_full_mcp::set_server_identity() before
//      run_server() (or before build_default_server()); applied after all
//      plugins ran, so it always wins;
//   2. a plugin: state.set_server_identity() while it registers. The FIRST
//      plugin that sets one wins (plugins run in registration order); later
//      calls are ignored and return false;
//   3. the library default: name "asio-full-mcp", version
//      ASIO_FULL_MCP_VERSION (version.hpp), nothing else.
//
// Empty optional fields are left out of serverInfo; an empty name or
// version falls back to the library default's.
// ============================================================================

struct ServerIdentity {
    std::string name = {};         // serverInfo.name (required by MCP)
    std::string version = {};      // serverInfo.version (required by MCP)
    std::string title = {};        // serverInfo.title, human-readable (2025-06-18)
    std::string website_url = {};  // serverInfo.websiteUrl (2025-11-25)
    json icons = json::array();    // serverInfo.icons (2025-11-25): [{src, mimeType, sizes}]
};

namespace asio_full_mcp {

// The identity of a server nobody configured.
ServerIdentity default_server_identity();

// The serverInfo object for `identity` (empty fields left out, empty
// name/version replaced by the default's).
json server_info_json(const ServerIdentity& identity);

// Application override (rule 1 above). Call before run_server(); the last
// call wins. Thread-unsafe by design, like add_plugin().
void set_server_identity(ServerIdentity identity);

// Forgets the application override (tests).
void clear_server_identity();

// The application override, if any.
std::optional<ServerIdentity> app_server_identity();

} // namespace asio_full_mcp

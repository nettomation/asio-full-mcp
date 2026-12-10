// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>
#include <vector>

// ============================================================================
// DNS-rebinding protection of the HTTP transport (README "Security")
//
// A web page can make a browser send requests to a server on the user's own
// machine or network (DNS rebinding: the attacker's host name resolves to
// 127.0.0.1). The browser then sends the attacker's name in `Host` and the
// attacker's page in `Origin`. While this is on, every HTTP request
// (/mcp, OAuth endpoints, pages, WebSocket upgrades) must name an allowed
// host in `Host` and, if it sends one, in `Origin`; otherwise it is refused
// before anything else runs (400 without Host, 403 otherwise).
//
// localhost, 127.0.0.1 and ::1 are always allowed. run_server() fills this
// from ServerOptions and the environment (MCP_DNS_REBINDING_PROTECTION,
// MCP_ALLOWED_HOSTS); a state built without run_server() has it on with
// only those three hosts.
// ============================================================================

struct HostValidation {
    bool enabled = true;
    // Further allowed hosts: lower-case host names or IP addresses, without
    // port and without IPv6 brackets ("mcp.example.com", "192.0.2.10",
    // "2001:db8::1"). Compared case-insensitively with the host part of
    // Host / Origin; the port is ignored.
    std::vector<std::string> allowed_hosts = {};
};

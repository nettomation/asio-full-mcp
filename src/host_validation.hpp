// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/host_validation.hpp"

#include <array>

// ============================================================================
// Host / Origin validation (DNS-rebinding protection), see the public
// asio_full_mcp/host_validation.hpp for what it protects against.
//
// The HTTP transport calls check_host_and_origin() first thing for every
// request it reads (http_transport.cpp); run_server() builds the
// configuration with resolve_host_validation() and logs it.
// ============================================================================

namespace host_validation {

// Always allowed, whatever the configuration says.
inline constexpr std::array<std::string_view, 3> kLoopbackHosts = {"localhost", "127.0.0.1", "::1"};

// Host part of an HTTP authority ("Host" header value, X-Forwarded-Host
// entry, or the part of an Origin after "://"), lower-cased, without port
// and IPv6 brackets: "Example.COM:8080" -> "example.com",
// "[::1]:8080" -> "::1". nullopt when it is empty or not a plain host
// (user info, path, spaces, a non-numeric port, unbalanced brackets, ...).
std::optional<std::string> host_of_authority(std::string_view authority);

// Host of an Origin header value ("http://localhost:3000" -> "localhost").
// nullopt for "null" and anything that is not <scheme>://<authority>.
std::optional<std::string> host_of_origin(std::string_view origin);

// True for localhost, 127.0.0.1, ::1 and the configured hosts. `host` is
// already normalized (host_of_authority()).
bool host_allowed(const HostValidation& config, std::string_view host);

enum class Verdict {
    allowed,
    missing_host,        // no Host header, an empty one, or several: 400
    host_not_allowed,    // 403
    origin_not_allowed,  // 403 (also "Origin: null" and unparsable values)
};

struct Result {
    Verdict verdict = Verdict::allowed;
    std::string header;  // the header that failed ("Host", "Origin", "X-Forwarded-Host")
    std::string value;   // its raw value (attacker data: log only via printable())
};

// Checks one request. `trusted_proxy_peer` (from_trusted_proxy(peer)): a
// local proxy's X-Forwarded-Host must name an allowed host too, since that
// is the host the client used and the one public URLs are built from.
Result check_host_and_origin(const HostValidation& config, const http::request<http::string_body>& req,
                             bool trusted_proxy_peer);

// "0"/"false"/"off" -> false, "1"/"true"/"on" -> true (any case), else nullopt.
std::optional<bool> parse_switch(std::string_view value);

struct Resolved {
    HostValidation config;
    std::string enabled_by;             // "ServerOptions", "MCP_DNS_REBINDING_PROTECTION" or "default"
    std::vector<std::string> warnings;  // ignored invalid values, for the startup log
};

// The effective configuration. On/off: `code_enabled` (ServerOptions) if
// set, else `env_enabled` (MCP_DNS_REBINDING_PROTECTION) if set and valid,
// else on. Allowed hosts: the comma-separated `env_hosts`
// (MCP_ALLOWED_HOSTS) plus `code_hosts` (ServerOptions), normalized like
// host_of_authority(), duplicates and the built-in loopback names dropped.
// Null pointers mean "variable not set".
Resolved resolve_host_validation(std::optional<bool> code_enabled, const std::vector<std::string>& code_hosts,
                                 const char* env_enabled, const char* env_hosts);

// Startup log line: "DNS-rebinding protection: on (allowed hosts: ...)" or
// "... off (...)".
std::string describe(const Resolved& resolved);

// `value` cut to `max_length` characters with control and non-ASCII bytes
// replaced by '?', for logging client-controlled header values.
std::string printable(std::string_view value, std::size_t max_length = 80);

// Logs a rejected value once per distinct (header, value) pair, at most
// kMaxLoggedRejections pairs per process, so a flood of requests cannot
// flood the log. Returns whether it wrote a line.
inline constexpr std::size_t kMaxLoggedRejections = 100;
bool log_rejection_once(const Result& result, const std::string& peer);

} // namespace host_validation

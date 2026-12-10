// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "host_validation.hpp"

#include <unordered_set>

namespace host_validation {

namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = lower(c);
    return out;
}

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(" \t");
    return s.substr(first, last - first + 1);
}

bool all_digits(std::string_view s) {
    return !s.empty() && s.size() <= 5 && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Letters, digits, '-', '.', '_' (registered names and IPv4 addresses).
bool valid_name(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
               c == '_';
    });
}

// Hex digits, ':' and '.' (IPv6, with an embedded IPv4 tail).
bool valid_ipv6(std::string_view s) {
    return s.find(':') != std::string_view::npos && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == ':' || c == '.';
    });
}

} // namespace

std::optional<std::string> host_of_authority(std::string_view authority) {
    if (authority.empty()) return std::nullopt;
    if (authority.front() == '[') {  // "[::1]" or "[::1]:8080"
        const auto close = authority.find(']');
        if (close == std::string_view::npos) return std::nullopt;
        const std::string_view host = authority.substr(1, close - 1);
        const std::string_view rest = authority.substr(close + 1);
        if (!valid_ipv6(host)) return std::nullopt;
        if (!rest.empty() && (rest.front() != ':' || !all_digits(rest.substr(1)))) return std::nullopt;
        return to_lower(host);
    }
    const auto colon = authority.find(':');
    if (colon != std::string_view::npos && authority.find(':', colon + 1) != std::string_view::npos) {
        // Several colons without brackets: a bare IPv6 address (no port possible).
        if (!valid_ipv6(authority)) return std::nullopt;
        return to_lower(authority);
    }
    const std::string_view host = authority.substr(0, colon);
    if (colon != std::string_view::npos && !all_digits(authority.substr(colon + 1))) return std::nullopt;
    if (!valid_name(host)) return std::nullopt;
    return to_lower(host);
}

std::optional<std::string> host_of_origin(std::string_view origin) {
    const auto sep = origin.find("://");
    if (sep == std::string_view::npos || sep == 0) return std::nullopt;  // also "null"
    for (char c : origin.substr(0, sep)) {
        const char l = lower(c);
        if (!((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '+' || l == '-' || l == '.')) return std::nullopt;
    }
    return host_of_authority(origin.substr(sep + 3));  // a path or user info makes it unparsable
}

bool host_allowed(const HostValidation& config, std::string_view host) {
    if (std::find(kLoopbackHosts.begin(), kLoopbackHosts.end(), host) != kLoopbackHosts.end()) return true;
    return std::find(config.allowed_hosts.begin(), config.allowed_hosts.end(), host) != config.allowed_hosts.end();
}

Result check_host_and_origin(const HostValidation& config, const http::request<http::string_body>& req,
                             bool trusted_proxy_peer) {
    if (!config.enabled) return {};
    const auto host = req.find(http::field::host);
    if (host == req.end() || trim(host->value()).empty() || req.count(http::field::host) > 1) {
        return {Verdict::missing_host, "Host", host == req.end() ? "" : std::string(host->value())};
    }
    const auto allowed = [&config](const std::optional<std::string>& h) { return h && host_allowed(config, *h); };
    if (!allowed(host_of_authority(trim(host->value())))) {
        return {Verdict::host_not_allowed, "Host", std::string(host->value())};
    }
    if (trusted_proxy_peer) {
        if (const auto fh = req.find("X-Forwarded-Host"); fh != req.end() && !fh->value().empty()) {
            std::string_view rest = fh->value();
            while (true) {  // "a.example, b.example": every entry must be allowed
                const auto comma = rest.find(',');
                if (!allowed(host_of_authority(trim(rest.substr(0, comma))))) {
                    return {Verdict::host_not_allowed, "X-Forwarded-Host", std::string(fh->value())};
                }
                if (comma == std::string_view::npos) break;
                rest = rest.substr(comma + 1);
            }
        }
    }
    // Every Origin header present must name an allowed host ("null" never does).
    for (const auto& field : req) {
        if (field.name() == http::field::origin && !allowed(host_of_origin(trim(field.value())))) {
            return {Verdict::origin_not_allowed, "Origin", std::string(field.value())};
        }
    }
    return {};
}

std::optional<bool> parse_switch(std::string_view value) {
    const std::string v = to_lower(trim(value));
    if (v == "0" || v == "false" || v == "off") return false;
    if (v == "1" || v == "true" || v == "on") return true;
    return std::nullopt;
}

Resolved resolve_host_validation(std::optional<bool> code_enabled, const std::vector<std::string>& code_hosts,
                                 const char* env_enabled, const char* env_hosts) {
    Resolved r;
    if (code_enabled) {
        r.config.enabled = *code_enabled;
        r.enabled_by = "ServerOptions";
    } else if (env_enabled && *env_enabled) {
        if (const auto parsed = parse_switch(env_enabled)) {
            r.config.enabled = *parsed;
            r.enabled_by = "MCP_DNS_REBINDING_PROTECTION";
        } else {
            r.enabled_by = "default";
            r.warnings.push_back("MCP_DNS_REBINDING_PROTECTION='" + printable(env_enabled, 40) +
                                 "' is not 0/1/false/true/off/on; protection stays on");
        }
    } else {
        r.enabled_by = "default";
    }

    auto add = [&r](std::string_view entry, const char* source) {
        entry = trim(entry);
        if (entry.empty()) return;
        const auto host = host_of_authority(entry);
        if (!host) {
            r.warnings.push_back(std::string("ignoring invalid host '") + printable(entry, 80) + "' in " + source);
            return;
        }
        if (host_allowed(r.config, *host)) return;  // loopback or duplicate
        r.config.allowed_hosts.push_back(*host);
    };
    if (env_hosts) {
        std::string_view rest = env_hosts;
        while (true) {
            const auto comma = rest.find(',');
            add(rest.substr(0, comma), "MCP_ALLOWED_HOSTS");
            if (comma == std::string_view::npos) break;
            rest = rest.substr(comma + 1);
        }
    }
    for (const auto& h : code_hosts) add(h, "ServerOptions::allowed_hosts");
    return r;
}

std::string describe(const Resolved& resolved) {
    if (!resolved.config.enabled) {
        return "DNS-rebinding protection: off (set by " + resolved.enabled_by + "); Host and Origin are not checked";
    }
    std::string hosts;
    for (auto h : kLoopbackHosts) hosts += (hosts.empty() ? "" : ", ") + std::string(h);
    for (const auto& h : resolved.config.allowed_hosts) hosts += ", " + h;
    return "DNS-rebinding protection: on (allowed hosts: " + hosts + ")";
}

std::string printable(std::string_view value, std::size_t max_length) {
    std::string out;
    for (char c : value.substr(0, max_length)) {
        const auto u = static_cast<unsigned char>(c);
        out += (u < 0x20 || u >= 0x7f) ? '?' : c;
    }
    if (value.size() > max_length) out += "...";
    return out;
}

bool log_rejection_once(const Result& result, const std::string& peer) {
    static std::mutex mutex;
    static std::unordered_set<std::string> seen;
    static bool limit_reported = false;
    const std::string value = printable(result.value);
    {
        std::lock_guard lock(mutex);
        if (seen.size() >= kMaxLoggedRejections) {
            if (limit_reported) return false;
            limit_reported = true;
            std::cerr << "Warning: DNS-rebinding protection rejected more than " << kMaxLoggedRejections
                      << " distinct Host/Origin values; further ones are not logged\n";
            return false;
        }
        if (!seen.insert(result.header + '\n' + value).second) return false;
    }
    std::cerr << "Warning: DNS-rebinding protection rejected " << result.header << " '" << value << "' from "
              << peer << " (an expected host name belongs in MCP_ALLOWED_HOSTS)\n";
    return true;
}

} // namespace host_validation

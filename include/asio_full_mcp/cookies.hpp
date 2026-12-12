// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "http_response.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

// ============================================================================
// Cookies for plugin pages (RFC 6265)
//
//   if (auto sid = cookie_value(r.req, "sid")) { ... }
//   set_cookie(res, "sid", token, CookieOptions{.max_age = std::chrono::hours(12), .secure = true});
//
// cookie_value() reads the request's Cookie header(s); set_cookie() appends
// one Set-Cookie header (call it once per cookie). Defaults are the strict
// ones: HttpOnly, SameSite=Strict, Path=/, a session cookie. Set `secure`
// for HTTPS deployments. Removing a cookie: set it again with an empty value
// and max_age = 0s.
// ============================================================================

struct CookieOptions {
    std::optional<std::chrono::seconds> max_age = std::nullopt;  // nullopt = session cookie; 0s deletes
    std::string path = "/";                                       // empty = no Path attribute
    bool http_only = true;                                        // not readable by page scripts
    bool secure = false;                                          // sent over HTTPS only
    std::string same_site = "Strict";                             // "Strict", "Lax", "None" (needs secure) or ""
};

namespace cookie_detail {

// RFC 7230 token characters (cookie-name).
inline bool is_token_char(char c) {
    const auto u = static_cast<unsigned char>(c);
    if (u <= 0x20 || u >= 0x7f) return false;
    return std::string_view("()<>@,;:\\\"/[]?={}").find(c) == std::string_view::npos;
}

// RFC 6265 cookie-octet: visible ASCII except '"', ',', ';' and '\'.
inline bool is_cookie_octet(char c) {
    const auto u = static_cast<unsigned char>(c);
    return u >= 0x21 && u <= 0x7e && c != '"' && c != ',' && c != ';' && c != '\\';
}

inline std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

} // namespace cookie_detail

// The value of cookie `name` from the request's Cookie header(s), or
// nullopt. Pairs are separated by ";" (whitespace around them ignored); a
// value in double quotes is returned without them. When the name occurs
// more than once (browsers send the most specific path first), the first
// wins. Values are returned as sent (no percent-decoding).
inline std::optional<std::string> cookie_value(const http::request<http::string_body>& req, std::string_view name) {
    if (name.empty()) return std::nullopt;
    const auto [first, last] = req.equal_range(http::field::cookie);
    for (auto field = first; field != last; ++field) {
        std::string_view rest = field->value();
        while (!rest.empty()) {
            const auto semi = rest.find(';');
            const std::string_view pair = cookie_detail::trim(rest.substr(0, semi));
            rest = semi == std::string_view::npos ? std::string_view{} : rest.substr(semi + 1);
            const auto eq = pair.find('=');
            if (eq == std::string_view::npos || cookie_detail::trim(pair.substr(0, eq)) != name) continue;
            std::string_view value = cookie_detail::trim(pair.substr(eq + 1));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
                value = value.substr(1, value.size() - 2);
            }
            return std::string(value);
        }
    }
    return std::nullopt;
}

// Appends one Set-Cookie header to `res`. Throws std::invalid_argument for a
// name that is not an RFC 7230 token, a value with characters outside the
// RFC 6265 cookie-octet set (space, '"', ',', ';', '\', control characters
// such as CR/LF, non-ASCII: encode such data first, e.g. base64url), a path
// with ';' or control characters, a same_site other than
// Strict/Lax/None/"" and SameSite=None without secure (browsers drop it).
inline void set_cookie(HttpResponse& res, std::string_view name, std::string_view value,
                       const CookieOptions& options = {}) {
    if (name.empty() || !std::all_of(name.begin(), name.end(), cookie_detail::is_token_char)) {
        throw std::invalid_argument("invalid cookie name");
    }
    if (!std::all_of(value.begin(), value.end(), cookie_detail::is_cookie_octet)) {
        throw std::invalid_argument("invalid cookie value");
    }
    const bool bad_path = std::any_of(options.path.begin(), options.path.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20 || u >= 0x7f || c == ';';
    });
    if (bad_path) throw std::invalid_argument("invalid cookie path");
    const std::string& same_site = options.same_site;
    if (same_site != "Strict" && same_site != "Lax" && same_site != "None" && !same_site.empty()) {
        throw std::invalid_argument("invalid cookie SameSite value");
    }
    if (same_site == "None" && !options.secure) {
        throw std::invalid_argument("SameSite=None needs secure = true");
    }
    std::string header;
    header.reserve(name.size() + value.size() + 64);
    header.append(name).append("=").append(value);
    if (options.max_age) header += "; Max-Age=" + std::to_string(std::max<long long>(0, options.max_age->count()));
    if (!options.path.empty()) header += "; Path=" + options.path;
    if (options.secure) header += "; Secure";
    if (options.http_only) header += "; HttpOnly";
    if (!same_site.empty()) header += "; SameSite=" + same_site;
    res.insert(http::field::set_cookie, header);
}

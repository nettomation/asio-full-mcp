// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

#include <optional>

// ============================================================================
// HTTP response building
//
// One place for the responses the server writes: the /mcp transport, the
// core OAuth server, plugin pages and static files all start from these
// helpers, so every response carries the same Server header and the pages
// the same security headers.
//
// The helpers set headers in a fixed order and leave keep-alive alone unless
// asked (route responses get it from the transport, which can only turn it
// off). Content-Length is set by whoever writes the response
// (prepare_payload()).
// ============================================================================

using HttpResponse = http::response<http::string_body>;

// Value of the Server header on every HTTP response.
inline constexpr std::string_view kServerName = "Boost.Beast-MCP";
inline constexpr std::string_view kPlainTextType = "text/plain; charset=utf-8";

// Cache-Control of a JSON response.
enum class Caching {
    unset,            // no Cache-Control header
    no_store,         // Cache-Control: no-store
    no_store_pragma,  // no-store + Pragma: no-cache (OAuth responses, RFC 6749 5.1)
    public_5min,      // Cache-Control: public, max-age=300 (metadata documents)
};

// `status` with the Server header; Content-Type only when `body` is not
// empty. Sets keep-alive when `keep_alive` is given.
HttpResponse text_response(unsigned int version, http::status status, std::string body = "",
                           std::optional<bool> keep_alive = std::nullopt,
                           std::string_view content_type = kPlainTextType);

// `body` serialized as application/json.
HttpResponse json_response(unsigned int version, http::status status, const json& body,
                           Caching caching = Caching::unset);

// 405 with the Allow header. The two-argument form explains the allowed
// methods in a plain-text body ("Method not allowed. Use GET."); pass an
// explicit body ("" for none) otherwise.
HttpResponse method_not_allowed(unsigned int version, std::string_view allow);
HttpResponse method_not_allowed(unsigned int version, std::string_view allow, std::string body);

// Redirect (`status` 301, 302, ...) to `location`, without a body.
HttpResponse redirect(unsigned int version, http::status status, std::string_view location);

// Headers for every HTML page and sign-in redirect: no caching, framing or
// Referer leaks. `form_target` (an origin, e.g. "https://claude.ai") is added
// to the CSP form-action list: browsers apply form-action to the redirect
// that follows a form POST, and the sign-in form redirects back to the MCP
// client.
void set_security_headers(HttpResponse& res, std::string_view form_target = "");

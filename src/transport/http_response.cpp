// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/http_response.hpp"

HttpResponse text_response(unsigned int version, http::status status, std::string body,
                           std::optional<bool> keep_alive, std::string_view content_type) {
    HttpResponse res{status, version};
    res.set(http::field::server, kServerName);
    if (!body.empty()) res.set(http::field::content_type, content_type);
    res.body() = std::move(body);
    if (keep_alive) res.keep_alive(*keep_alive);
    return res;
}

HttpResponse json_response(unsigned int version, http::status status, const json& body, Caching caching) {
    HttpResponse res{status, version};
    res.set(http::field::server, kServerName);
    res.set(http::field::content_type, "application/json");
    switch (caching) {
    case Caching::unset:
        break;
    case Caching::no_store:
        res.set(http::field::cache_control, "no-store");
        break;
    case Caching::no_store_pragma:
        res.set(http::field::cache_control, "no-store");
        res.set(http::field::pragma, "no-cache");
        break;
    case Caching::public_5min:
        res.set(http::field::cache_control, "public, max-age=300");
        break;
    }
    res.body() = body.dump();
    return res;
}

HttpResponse method_not_allowed(unsigned int version, std::string_view allow) {
    return method_not_allowed(version, allow, "Method not allowed. Use " + std::string(allow) + ".");
}

HttpResponse method_not_allowed(unsigned int version, std::string_view allow, std::string body) {
    HttpResponse res{http::status::method_not_allowed, version};
    res.set(http::field::server, kServerName);
    res.set(http::field::allow, allow);
    if (!body.empty()) res.set(http::field::content_type, kPlainTextType);
    res.body() = std::move(body);
    return res;
}

HttpResponse redirect(unsigned int version, http::status status, std::string_view location) {
    HttpResponse res{status, version};
    res.set(http::field::server, kServerName);
    res.set(http::field::location, location);
    return res;
}

void set_security_headers(HttpResponse& res, std::string_view form_target) {
    // no-transform: proxies (Cloudflare) must not rewrite the pages; e.g.
    // its e-mail obfuscation would hide addresses behind a script our CSP
    // blocks.
    res.set(http::field::cache_control, "no-store, no-transform");
    res.set(http::field::pragma, "no-cache");
    res.set("X-Content-Type-Options", "nosniff");
    res.set("X-Frame-Options", "DENY");
    // same-origin, not no-referrer: under no-referrer browsers send
    // "Origin: null" with form POSTs (Fetch spec), which the DNS-rebinding
    // protection refuses, so the sign-in form would fail. same-origin still
    // never sends a Referer to another site.
    res.set("Referrer-Policy", "same-origin");
    res.set("Content-Security-Policy",
            "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
            "form-action 'self'" + (form_target.empty() ? std::string() : " " + std::string(form_target)) +
            "; frame-ancestors 'none'; base-uri 'none'");
}

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "http_response.hpp"

// ============================================================================
// HTML pages: the shared page frame of the library's pages
//
// The core's sign-in page is built with these, and plugins use them for
// their own pages (HttpRouteRegistry, http_routes.hpp), e.g. a front page
// at "/", so all pages look alike and send the same security headers.
//
//   - html_escape(): text -> HTML-safe text;
//   - page_head(): <head> with the shared style and the opening <body>;
//   - page_response(): the HTML response with the security headers of
//     http_response.hpp.
//
// Namespace mcp_oauth, like the sign-in page they were written for.
// ============================================================================

namespace mcp_oauth {

inline std::string html_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += c;
        }
    }
    return out;
}

// One page response with the security headers (http_response.hpp).
inline HttpResponse page_response(
    unsigned int version, http::status status, bool keep_alive, std::string body,
    std::string_view form_target = "", std::chrono::seconds retry_after = std::chrono::seconds(0)
) {
    // Cloudflare's documented markers that switch off its e-mail obfuscation
    // for the enclosed content (in addition to no-transform in the headers).
    if (auto open = body.find("<body>"); open != std::string::npos) body.insert(open + 6, "<!--email_off-->");
    if (auto close = body.rfind("</body>"); close != std::string::npos) body.insert(close, "<!--/email_off-->");
    auto res = text_response(version, status, std::move(body), std::nullopt, "text/html; charset=utf-8");
    set_security_headers(res, form_target);
    if (retry_after.count() > 0) res.set(http::field::retry_after, std::to_string(retry_after.count()));
    res.keep_alive(keep_alive);
    return res;
}

// Shared <head> and opening <body>. `title` is a literal without markup.
// Links the server icon (/icon.svg, /icon.png) for plugins that serve one.
inline std::string page_head(std::string_view title) {
    return std::string("<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
        "<link rel=\"icon\" type=\"image/svg+xml\" href=\"/icon.svg\">"
        "<link rel=\"icon\" type=\"image/png\" sizes=\"256x256\" href=\"/icon.png\">"
        "<link rel=\"apple-touch-icon\" href=\"/icon.png\"><title>") + std::string(title) +
        "</title><style>"
        "body{font-family:system-ui,sans-serif;max-width:640px;margin:32px auto;padding:0 16px;line-height:1.5;color:#222;}"
        "h2{margin-bottom:4px;}h3{margin-top:28px;}"
        ".lead{color:#555;margin-top:0;}"
        "input{width:100%;padding:10px;margin:6px 0 12px;box-sizing:border-box;font-size:16px;}"
        "button{padding:8px 16px;font-size:15px;cursor:pointer;}"
        ".box{word-break:break-all;white-space:pre-wrap;background:#f4f4f4;padding:12px;border-radius:6px;"
        "font-family:ui-monospace,monospace;font-size:14px;margin:6px 0;}"
        ".step{background:#fafafa;border:1px solid #e3e3e3;border-radius:8px;padding:4px 16px 12px;margin:16px 0;}"
        ".error{color:#b00020;font-weight:bold;}"
        ".muted{color:#666;font-size:14px;}"
        ".donate{display:inline-block;padding:10px 18px;border-radius:8px;background:#F59E0B;color:#1F2937;"
        "font-weight:bold;text-decoration:none;}.donate:hover{background:#FCD34D;}"
        "</style>"
        "<script>function copyText(id){navigator.clipboard.writeText(document.getElementById(id).innerText);}</script>"
        "</head><body>";
}

} // namespace mcp_oauth

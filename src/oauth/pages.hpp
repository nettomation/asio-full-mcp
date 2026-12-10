// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/env.hpp"
#include "asio_full_mcp/html_page.hpp"
#include "asio_full_mcp/oauth_provider.hpp"
#include "rate_limiter.hpp"
#include <limits>
#include "crypto.hpp"

// ============================================================================
// HTML pages of the core OAuth server, and their abuse protection
//
//   - form_field(): form/query parsing;
//   - render_sign_in_page(): the /authorize page, built from the provider's
//     fields and texts (SignInField, SignInTexts in the public
//     asio_full_mcp/oauth_provider.hpp) with the page frame of the public
//     asio_full_mcp/html_page.hpp (html_escape, page_head, page_response);
//   - sign_in_limiter(): per-client and global rate limit of sign-in POSTs,
//     the unauthenticated endpoint that does real work (the provider's
//     verify()). Clients are identified via trusted_proxy.hpp.
//
// Tunables (environment, read once):
//   MCP_OAUTH_LOGIN_MAX_ATTEMPTS     POSTs per client per window   (default 5)
//   MCP_OAUTH_LOGIN_WINDOW_SECONDS   window length                 (default 900)
//   MCP_OAUTH_LOGIN_GLOBAL_MAX       POSTs from all clients/window (default 100)
//   MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE  "Try the demo" sign-ins from all
//                                    clients per minute (default 30). The demo
//                                    button uses the per-client limit above but
//                                    not the global one
// ============================================================================

namespace mcp_oauth {

inline RateLimiter& sign_in_limiter() {
    static RateLimiter instance(
        static_cast<std::size_t>(env_long("MCP_OAUTH_LOGIN_MAX_ATTEMPTS", 5, 1)),
        std::chrono::seconds(env_long("MCP_OAUTH_LOGIN_WINDOW_SECONDS", 900, 1)),
        static_cast<std::size_t>(env_long("MCP_OAUTH_LOGIN_GLOBAL_MAX", 100, 1)));
    return instance;
}

// Per-client limit for the "Try the demo" button: same per-client settings as
// sign_in_limiter(), but it does not share that limiter's global budget, so
// many demo visitors can't lock real accounts out of signing in.
inline RateLimiter& demo_client_limiter() {
    static RateLimiter instance(
        static_cast<std::size_t>(env_long("MCP_OAUTH_LOGIN_MAX_ATTEMPTS", 5, 1)),
        std::chrono::seconds(env_long("MCP_OAUTH_LOGIN_WINDOW_SECONDS", 900, 1)),
        std::numeric_limits<std::size_t>::max());
    return instance;
}

// Global cap on demo sign-ins: each one creates demo state (e.g. a simulated
// device), so many clients together must not churn it. 30/min copes with a
// burst of interest; plugins typically replace the least-recently-used demo
// state first.
inline RateLimiter make_demo_sign_in_limiter() {
    const auto per_minute = static_cast<std::size_t>(env_long("MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE", 30, 1));
    return RateLimiter(per_minute, std::chrono::seconds(60), per_minute);
}

inline RateLimiter& demo_sign_in_limiter() {
    static RateLimiter instance = make_demo_sign_in_limiter();
    return instance;
}

// Largest /authorize, /register or /token request body accepted.
constexpr std::size_t kMaxRequestBodyBytes = 16384;

// Value of one field of an application/x-www-form-urlencoded body or a query
// string, decoded ('+' -> space, %XX -> byte); "" if the field is absent.
inline std::string form_field(std::string_view body, std::string_view key) {
    const std::string needle = std::string(key) + "=";
    size_t pos = 0;
    while (pos < body.size()) {
        size_t amp = body.find('&', pos);
        std::string_view pair = body.substr(pos, amp == std::string_view::npos ? std::string_view::npos : amp - pos);
        if (pair.substr(0, needle.size()) == needle) {
            const std::string_view encoded = pair.substr(needle.size());
            std::string decoded;
            decoded.reserve(encoded.size());
            for (size_t i = 0; i < encoded.size(); ++i) {
                const char c = encoded[i];
                if (c == '+') {
                    decoded += ' ';
                    continue;
                }
                if (c == '%' && i + 2 < encoded.size()) {
                    const int hi = hex_val(encoded[i + 1]);
                    const int lo = hex_val(encoded[i + 2]);
                    if (hi >= 0 && lo >= 0) {
                        decoded += static_cast<char>((hi << 4) | lo);
                        i += 2;
                        continue;
                    }
                }
                decoded += c;
            }
            return decoded;
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return "";
}

// ---------------------------------------------------------------------------
// Sign-in page
// ---------------------------------------------------------------------------

struct SignInPageView {
    std::string client_name;   // from the registration or the client's metadata document
    std::string client_host;   // domain that vouches for the client: its metadata URL's host,
                               // else the redirect URI's host
    std::string return_host;   // redirect URI host, when it differs from client_host
    std::vector<std::pair<std::string, std::string>> hidden;  // OAuth request, re-posted with the form
    std::string error;         // shown under the form
    std::string fatal;         // non-empty: show only this error, no form
    bool demo_button = false;  // show the "Try the demo" form (OAuthProvider::demo)
};

inline std::string render_sign_in_page(const SignInTexts& t, const std::vector<SignInField>& fields,
                                       const SignInPageView& v) {
    const std::string footer = t.footer_html ? t.footer_html() : std::string();
    std::ostringstream html;
    html << page_head(html_escape(t.page_title)) << "<h2>" << html_escape(t.heading) << "</h2>";
    if (!v.fatal.empty()) {
        html << "<p class=\"error\">" << html_escape(v.fatal) << "</p>" << t.fatal_help_html << footer
             << "</body></html>";
        return html.str();
    }
    html << "<p class=\"lead\"><b>" << html_escape(v.client_name) << "</b> ("
         << html_escape(v.client_host) << ") wants to connect to " << html_escape(t.connect_target) << ".</p>";
    if (!v.return_host.empty()) {
        html << "<p class=\"muted\">After signing in you are sent to <b>" << html_escape(v.return_host)
             << "</b>.</p>";
    }
    // The OAuth request, re-posted by each form.
    auto form_start = [&html, &v] {
        html << "<form method=\"POST\" action=\"/authorize\">";
        for (const auto& [name, value] : v.hidden) {
            html << "<input type=\"hidden\" name=\"" << html_escape(name) << "\" value=\"" << html_escape(value) << "\">";
        }
    };
    html << t.intro_html;
    form_start();
    for (const auto& f : fields) {
        html << "<label>" << html_escape(f.label) << "</label>"
             << "<input type=\"" << html_escape(f.type) << "\" name=\"" << html_escape(f.name)
             << "\" autocomplete=\"" << html_escape(f.autocomplete) << "\" required>";
        if (!f.help.empty()) html << "<p class=\"muted\">" << html_escape(f.help) << "</p>";
    }
    html << "<button type=\"submit\">" << html_escape(t.submit_label) << "</button></form>";
    if (v.demo_button) {
        // Same OAuth request, demo=1 instead of credentials. Plain form post:
        // no JavaScript, so the page's CSP stays as it is.
        form_start();
        html << "<input type=\"hidden\" name=\"demo\" value=\"1\">" << t.demo_note_html
             << "<button type=\"submit\">" << html_escape(t.demo_button_label) << "</button></form>";
    }
    if (!v.error.empty()) html << "<p class=\"error\">" << html_escape(v.error) << "</p>";
    if (t.after_form_html) html << t.after_form_html();
    html << footer << "</body></html>";
    return html.str();
}

} // namespace mcp_oauth

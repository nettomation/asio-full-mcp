// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

#include <map>

struct McpServerState;
class ToolContext;

// ============================================================================
// Sign-in for a plugin: the core OAuth 2.1 authorization server
//
// A plugin that wants its users to sign in describes the sign-in in an
// OAuthProvider (scope, form fields, page texts, verify()) and calls
// enable_oauth_server(). That adds
//
//   GET  /.well-known/oauth-authorization-server   RFC 8414 metadata
//   POST /register                                 dynamic client registration
//                                                  (or a Client ID Metadata Document URL as client_id)
//   GET  /authorize                                sign-in page (the provider's fields)
//   POST /authorize                                provider.verify(form) -> code
//                                                  (demo=1: optional demo sign-in, DemoSignIn)
//   POST /token                                    code / refresh token -> tokens
//
// and turns on the core's /mcp protection (enable_mcp_auth, mcp_auth.hpp)
// with the access tokens issued here. verify() returns a subject: a small
// JSON object the plugin needs later (an account id, or credentials for a
// cloud API). It is sealed into the tokens (MCP_OAUTH_TOKEN_KEY), and tool
// handlers get it back with signed_in_subject(ctx). The server stores
// nothing.
//
// One provider per server. The implementation (protocol, HTTP handlers,
// sign-in page, rate limits) is internal to the library. Helpers for a
// plugin's own pages: html_page.hpp.
// ============================================================================

namespace mcp_oauth {

// One input of the sign-in form. Every field is required.
struct SignInField {
    std::string name;                   // form field name, key in verify()'s form map
    std::string label;                  // plain text
    std::string type = "text";          // HTML input type: text, email, password, ...
    std::string autocomplete = "off";
    std::size_t max_bytes = 512;        // longer input is refused before verify()
    std::string help = "";              // optional plain-text hint under the input
};

// Wording of the sign-in page. Members ending in _html are trusted markup
// from the plugin; everything else is plain text and escaped.
struct SignInTexts {
    std::string page_title = "Sign in";            // <title>
    std::string heading = "Sign in";               // <h2>
    std::string connect_target = "this server";    // "<client> (<host>) wants to connect to <connect_target>."
    std::string intro_html = "";                   // above the form
    std::string submit_label = "Sign in and allow";
    // One-click demo (OAuthProvider::demo): its button, and an optional
    // trusted note next to it.
    std::string demo_button_label = "Try the demo";
    std::string demo_note_html = "";
    std::string fatal_help_html = "";              // under a fatal error (e.g. a link to setup help)
    // Below the form and at the end of every page; functions, so they may
    // depend on settings at render time. Empty = nothing.
    std::function<std::string()> after_form_html = nullptr;
    std::function<std::string()> footer_html = nullptr;
    // Errors shown on the page.
    std::string missing_fields = "Please fill in every field.";
    std::string too_long = "An entry is too long.";
    std::string rejected = "These details were not accepted. Check them and try again.";
    std::string unavailable = "Sign-in is not possible right now. Try again in a minute.";
};

using SignInForm = std::map<std::string, std::string>;  // field name -> value, every field non-empty

enum class SignInOutcome { ok, rejected, unavailable };

struct SignInResult {
    SignInOutcome outcome = SignInOutcome::rejected;
    json subject = json::object();  // ok: sealed into the tokens; must be a JSON object
    std::string message = "";       // optional: replaces the provider's default error text
};

// Optional one-click demo sign-in: a "Try the demo" button on the sign-in
// page (label: SignInTexts::demo_button_label) posts the same /authorize
// form with demo=1 and no credentials. The core mints a random identity
// (new_demo_identity()) and asks the provider for the subject to seal; the
// provider must make that identity a required part of its demo subjects
// (accept_subject), so every sign-in gets its own demo state, and the
// state survives token refreshes. The sign-in rate limit applies, plus a
// global cap on demo sign-ins per minute (MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE).
struct DemoSignIn {
    std::function<bool()> available;                              // show / accept the button now?
    std::function<json(const std::string& identity)> subject;     // subject for a new demo sign-in
};

struct OAuthProvider {
    std::string scope;                 // advertised and granted, e.g. "devices"
    std::string display_name;          // resource_name in the protected resource metadata
    std::vector<SignInField> fields;   // the sign-in form, in order
    // Checks a submitted form. Runs on the I/O thread: may co_await network
    // calls, must not block. Rejected / unavailable keep the user on the page.
    std::function<net::awaitable<SignInResult>(const SignInForm& form)> verify;
    SignInTexts texts = {};
    std::string documentation_path = "";  // e.g. "/docs": service_documentation in the metadata
    std::optional<DemoSignIn> demo = std::nullopt;
    // Optional: false rejects a sealed subject (/mcp answers 401, /token
    // invalid_grant), e.g. demo tokens from before the demo identity existed.
    std::function<bool(const json& subject)> accept_subject = nullptr;
};

// Serves the endpoints above for `provider` and protects /mcp with the
// access tokens they issue. Call once, from a plugin's registration
// function. Throws std::invalid_argument without scope, fields or verify.
void enable_oauth_server(McpServerState& state, OAuthProvider provider);

// The subject of the call's access token (what verify() returned), or
// std::nullopt without a valid token (stdio, expired, no OAuth server).
std::optional<json> signed_in_subject(const ToolContext& ctx);

// The provider's subject (what its verify() returned) inside a valid,
// unexpired access token; std::nullopt for anything else. `now` in seconds
// since the epoch (now_seconds()).
std::optional<json> subject_from_access_token(const std::string& token, long long now);

// 128 random bits, base64url: the identity of one demo sign-in.
std::string new_demo_identity();

// Seconds since the epoch (the clock of token expiry).
inline long long now_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace mcp_oauth

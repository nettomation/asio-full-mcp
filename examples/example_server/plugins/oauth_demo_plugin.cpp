// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/oauth_provider.hpp"

#include <openssl/crypto.h>

// ============================================================================
// Plugin: "oauth_demo" - sign-in (OAuth) for a plugin, the smallest version
//
// Shows how a plugin turns on the core OAuth 2.1 authorization server
// (asio_full_mcp/oauth_provider.hpp): describe the sign-in form, check it in verify(),
// return a subject, and read the subject back in a tool.
//
// DEMO ONLY: the one valid login comes from the environment and is compared
// in plain text. A real plugin checks the form against its own service
// (e.g. signs in to that service's API with the submitted credentials).
//
//   MCP_EXAMPLE_OAUTH_USER       user name (default "demo")
//   MCP_EXAMPLE_OAUTH_PASSWORD   password; unset = plugin off (/mcp stays open)
//   MCP_OAUTH_TOKEN_KEY          token key of the core, openssl rand -hex 32
//
// With the password set, /mcp needs a token, and the "whoami" tool returns
// the signed-in user name.
// ============================================================================

namespace {

std::string env_or(const char* name, const char* fallback) {
    const char* v = std::getenv(name);
    return v != nullptr && *v != '\0' ? v : fallback;
}

bool same(const std::string& a, const std::string& b) {
    return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

void register_oauth_demo(McpServerState& state) {
    const std::string password = env_or("MCP_EXAMPLE_OAUTH_PASSWORD", "");
    if (password.empty()) return;
    const std::string user = env_or("MCP_EXAMPLE_OAUTH_USER", "demo");

    // 1. The sign-in: scope, form fields, verify() and the page wording.
    mcp_oauth::OAuthProvider provider;
    provider.scope = "demo";
    provider.display_name = "OAuth demo";
    provider.fields = {
        {"username", "User name", "text", "username", 100, ""},
        {"password", "Password", "password", "current-password", 200, ""},
    };
    provider.verify = [user, password](const mcp_oauth::SignInForm& form)
            -> net::awaitable<mcp_oauth::SignInResult> {
        if (!same(form.at("username"), user) || !same(form.at("password"), password)) {
            co_return mcp_oauth::SignInResult{mcp_oauth::SignInOutcome::rejected, json::object(), ""};
        }
        // The subject is sealed into the tokens; keep it small.
        co_return mcp_oauth::SignInResult{mcp_oauth::SignInOutcome::ok, {{"user", form.at("username")}}, ""};
    };
    provider.texts.page_title = "Sign in - OAuth demo";
    provider.texts.heading = "OAuth demo";
    provider.texts.connect_target = "the demo server";
    provider.texts.rejected = "Wrong user name or password.";
    mcp_oauth::enable_oauth_server(state, std::move(provider));

    // 2. A tool that uses the signed-in subject.
    state.tools.register_tool({
        .name = "whoami",
        .description = "Returns the user name this connection signed in with (OAuth demo).",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            auto subject = mcp_oauth::signed_in_subject(ctx);
            if (!subject) co_return ToolRegistry::make_text_result("Not signed in.", true);
            co_return ToolRegistry::make_text_result("Signed in as " + subject->value("user", "?") + ".");
        },
        .annotations = {.title = "Who am I (OAuth demo)", .read_only = true, .destructive = false, .idempotent = true, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("oauth_demo", register_oauth_demo);

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"

#include <chrono>
#include <optional>
#include <string>

// ============================================================================
// Access tokens for tests (target asio_full_mcp::testing)
//
// The access tokens of the core OAuth server (oauth_provider.hpp) are sealed,
// not stored, so a test can make one for any subject without a sign-in:
//
//   asio_full_mcp::testing::oauth::TestKey key;   // MCP_OAUTH_TOKEN_KEY for the test
//   std::string token = asio_full_mcp::testing::make_access_token({{"account", "acc-1"}});
//   // Bearer token for /mcp, or DispatchOptions{.bearer_token = token}:
//   // signed_in_subject(ctx) in the tool returns {"account": "acc-1"}.
//
// The token has exactly the format POST /token issues, so the server accepts
// it like a real one (if the provider's accept_subject() agrees).
// ============================================================================

namespace asio_full_mcp::testing {

struct AccessTokenOptions {
    // Lifetime from now; zero or negative gives an already expired token.
    std::chrono::seconds valid_for = std::chrono::seconds(3600);
    // The token key as 64 hex digits; "" uses MCP_OAUTH_TOKEN_KEY (what the
    // server under test uses, e.g. set by oauth::TestKey).
    std::string key_hex = "";
    // Identifies the OAuth client the token was issued to (not checked by
    // the server).
    std::string client = "test-client";
};

// An access token for `subject` (a JSON object: what the provider's verify()
// returns). Throws std::invalid_argument when `subject` is not an object or
// the key is missing or not 64 hex digits.
std::string make_access_token(const json& subject, const AccessTokenOptions& options = {});

// The subject inside `token` if it is a valid, unexpired access token sealed
// under `key_hex` ("" = MCP_OAUTH_TOKEN_KEY); std::nullopt otherwise. The
// same check the server's /mcp protection makes (without the provider's
// accept_subject()). Throws std::invalid_argument for a malformed key.
std::optional<json> access_token_subject(const std::string& token, const std::string& key_hex = "");

}  // namespace asio_full_mcp::testing

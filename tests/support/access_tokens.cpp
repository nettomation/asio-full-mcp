// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/access_tokens.hpp"

#include "asio_full_mcp/oauth_provider.hpp"
#include "oauth/protocol.hpp"  // internal: compiled into the testing library, not installed

#include <cstdlib>
#include <stdexcept>

// The public test-token helpers on top of the core's own token code
// (oauth/protocol.hpp), so test tokens and real tokens can't drift apart.

namespace asio_full_mcp::testing {

namespace {

mcp_oauth::Key key_or_throw(const std::string& key_hex) {
    std::optional<mcp_oauth::Key> key;
    if (key_hex.empty()) {
        key = mcp_oauth::load_key();
        if (!key) throw std::invalid_argument("MCP_OAUTH_TOKEN_KEY is not set to 64 hex digits");
    } else {
        key = mcp_oauth::parse_key(key_hex);
        if (!key) throw std::invalid_argument("the token key must be 64 hex digits");
    }
    return *key;
}

}  // namespace

std::string make_access_token(const json& subject, const AccessTokenOptions& options) {
    if (!subject.is_object()) throw std::invalid_argument("make_access_token: the subject must be a JSON object");
    const mcp_oauth::Key key = key_or_throw(options.key_hex);
    const long long expires_at = mcp_oauth::now_seconds() + options.valid_for.count();
    auto token = mcp_oauth::seal_claims_with(
        key, mcp_oauth::access_token_claims(subject, mcp_oauth::sha256_base64url(options.client), expires_at));
    if (!token) throw std::runtime_error("make_access_token: sealing failed");
    return *token;
}

std::optional<json> access_token_subject(const std::string& token, const std::string& key_hex) {
    const mcp_oauth::Key key = key_or_throw(key_hex);
    return mcp_oauth::access_token_subject_claim(
        mcp_oauth::open_claims_with(key, token, "at", mcp_oauth::now_seconds()));
}

}  // namespace asio_full_mcp::testing

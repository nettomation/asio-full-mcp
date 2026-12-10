// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/base64.hpp"
#include <openssl/evp.h>
#include <openssl/rand.h>

// ============================================================================
// Sealed tokens: stateless AES-256-GCM encryption under MCP_OAUTH_TOKEN_KEY
//
// The core OAuth authorization server (oauth/protocol.hpp) needs no
// database: everything it issues - client ids, authorization codes, access
// and refresh tokens - is a small JSON document sealed with seal() and read
// back with open(). Codes and tokens carry the plugin's sign-in subject
// (OAuthProvider, asio_full_mcp/oauth_provider.hpp), which may hold credentials; the server
// never stores those anywhere else.
//
//   - Format: base64url(nonce || ciphertext || GCM tag). The GCM tag
//     guarantees the token was made by this server and not modified.
//   - Changing MCP_OAUTH_TOKEN_KEY invalidates everything issued so far (it no
//     longer decrypts), which is the desired behaviour after a key compromise.
//
// MCP_OAUTH_TOKEN_KEY format: 64 hex characters (32 bytes) for AES-256. Generate
// one with: openssl rand -hex 32
// ============================================================================

namespace mcp_oauth {

constexpr size_t kKeyBytes = 32;   // AES-256
constexpr size_t kIvBytes = 12;    // 96-bit GCM nonce (recommended size)
constexpr size_t kTagBytes = 16;   // 128-bit GCM authentication tag

inline int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Hex-decodes a token key (64 hex digits) into exactly kKeyBytes bytes.
// Returns std::nullopt if it is malformed.
inline std::optional<std::array<unsigned char, kKeyBytes>> parse_key(std::string_view hex) {
    if (hex.size() != kKeyBytes * 2) return std::nullopt;
    std::array<unsigned char, kKeyBytes> key{};
    for (size_t i = 0; i < kKeyBytes; ++i) {
        int hi = hex_val(hex[2 * i]);
        int lo = hex_val(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        key[i] = static_cast<unsigned char>((hi << 4) | lo);
    }
    return key;
}

// Reads and hex-decodes MCP_OAUTH_TOKEN_KEY into exactly kKeyBytes bytes.
// Returns std::nullopt if the env var is missing or malformed.
inline std::optional<std::array<unsigned char, kKeyBytes>> load_key() {
    const char* env = std::getenv("MCP_OAUTH_TOKEN_KEY");
    if (!env) return std::nullopt;
    return parse_key(env);
}

// Encrypts `plaintext` with AES-256-GCM under `key_bytes` using a fresh
// random nonce and returns base64url(nonce || ciphertext || tag).
// std::nullopt if encryption fails.
using Key = std::array<unsigned char, kKeyBytes>;

inline std::optional<std::string> seal_with(const Key& key_bytes, const std::string& plaintext) {
    const Key* key = &key_bytes;

    std::array<unsigned char, kIvBytes> iv{};
    if (RAND_bytes(iv.data(), static_cast<int>(iv.size())) != 1) return std::nullopt;

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return std::nullopt;
    std::optional<std::string> result;

    std::vector<unsigned char> ciphertext(plaintext.size());
    std::array<unsigned char, kTagBytes> tag{};
    int len = 0, total_len = 0;

    if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kIvBytes), nullptr) == 1 &&
        EVP_EncryptInit_ex(ctx, nullptr, nullptr, key->data(), iv.data()) == 1 &&
        EVP_EncryptUpdate(
            ctx, ciphertext.data(), &len,
            reinterpret_cast<const unsigned char*>(plaintext.data()),
            static_cast<int>(plaintext.size())
        ) == 1) {
        total_len = len;
        if (EVP_EncryptFinal_ex(ctx, ciphertext.data() + total_len, &len) == 1) {
            total_len += len;
            if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, static_cast<int>(kTagBytes), tag.data()) == 1) {
                std::vector<unsigned char> blob;
                blob.reserve(kIvBytes + total_len + kTagBytes);
                blob.insert(blob.end(), iv.begin(), iv.end());
                blob.insert(blob.end(), ciphertext.begin(), ciphertext.begin() + total_len);
                blob.insert(blob.end(), tag.begin(), tag.end());
                result = base64url_encode(blob.data(), blob.size());
            }
        }
    }

    EVP_CIPHER_CTX_free(ctx);
    return result;
}

// Decrypts a token made by seal_with(). std::nullopt if it is malformed, was
// sealed under a different key, or was modified (GCM tag check fails).
inline std::optional<std::string> open_with(const Key& key_bytes, const std::string& token) {
    const Key* key = &key_bytes;

    auto blob = base64url_decode(token);
    if (!blob || blob->size() < kIvBytes + kTagBytes) return std::nullopt;

    const unsigned char* iv = blob->data();
    size_t cipher_len = blob->size() - kIvBytes - kTagBytes;
    const unsigned char* cipher = blob->data() + kIvBytes;
    const unsigned char* tag = blob->data() + kIvBytes + cipher_len;

    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return std::nullopt;
    std::optional<std::string> result;

    std::vector<unsigned char> plain(cipher_len);
    int len = 0, total_len = 0;

    if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kIvBytes), nullptr) == 1 &&
        EVP_DecryptInit_ex(ctx, nullptr, nullptr, key->data(), iv) == 1 &&
        EVP_DecryptUpdate(ctx, plain.data(), &len, cipher, static_cast<int>(cipher_len)) == 1) {
        total_len = len;
        EVP_CIPHER_CTX_ctrl(
            ctx, EVP_CTRL_GCM_SET_TAG, static_cast<int>(kTagBytes),
            const_cast<unsigned char*>(tag)
        );
        if (EVP_DecryptFinal_ex(ctx, plain.data() + total_len, &len) == 1) {
            total_len += len;
            result = std::string(reinterpret_cast<char*>(plain.data()), total_len);
        }
    }

    EVP_CIPHER_CTX_free(ctx);
    return result;
}

// seal_with()/open_with() under MCP_OAUTH_TOKEN_KEY; std::nullopt when the
// key is missing or malformed.
inline std::optional<std::string> seal(const std::string& plaintext) {
    auto key = load_key();
    if (!key) return std::nullopt;
    return seal_with(*key, plaintext);
}

inline std::optional<std::string> open(const std::string& token) {
    auto key = load_key();
    if (!key) return std::nullopt;
    return open_with(*key, token);
}

} // namespace mcp_oauth

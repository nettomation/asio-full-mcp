// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/oauth_provider.hpp"
#include "crypto.hpp"
#include <openssl/sha.h>

// ============================================================================
// OAuth 2.1 authorization server of the core (protocol logic)
//
// Any plugin can turn it on with enable_oauth_server() (asio_full_mcp/oauth_provider.hpp)
// and an OAuthProvider that checks the sign-in form. How an MCP client
// (Claude, ChatGPT, Hermes, ...) gets a token:
//   1. It calls /mcp, gets 401 (mcp_auth.hpp) and reads the metadata:
//      /.well-known/oauth-protected-resource -> this server ->
//      /.well-known/oauth-authorization-server (authorization_server_metadata).
//   2. POST /register (RFC 7591 dynamic client registration): the client
//      names its redirect URIs and gets a client_id (register_client).
//      Or it skips registration and uses an https URL as client_id: a
//      Client ID Metadata Document (oauth/cimd.hpp).
//   3. The user's browser opens GET /authorize: the sign-in page asks for
//      the provider's fields. When the provider accepts them, the browser is
//      sent back to the client's redirect URI with a one-time code, valid
//      10 min (issue_code).
//   4. POST /token exchanges the code + PKCE verifier for an access token
//      (1 h) and a refresh token (30 days, renewed on every refresh)
//      (token_endpoint). The access token is the bearer token for /mcp.
//
// Stateless: client ids, codes and tokens are JSON claims sealed with
// AES-256-GCM (crypto.hpp, key MCP_OAUTH_TOKEN_KEY); "typ" keeps the kinds
// apart. Codes and tokens carry the provider's subject (claim "s", an
// opaque JSON object), so tool calls get it back without any server-side
// storage (subject_from_access_token). The only state is a short list of
// used codes (CodeReplayGuard), so each code works once.
//
// HTTP handling: oauth/server.hpp; HTML: oauth/pages.hpp. now_seconds()
// and subject_from_access_token(): public asio_full_mcp/oauth_provider.hpp
// (defined in oauth/server.cpp).
// ============================================================================

namespace mcp_oauth {

// RFC 6749 4.1.2 recommends at most 10 minutes. Apps that receive the
// redirect themselves exchange the code within seconds; the full 10 minutes
// leave time to copy the redirect URL by hand (e.g. Hermes on a headless
// machine, signed in from a phone). Each code still works only once.
constexpr long long kCodeTtlSeconds = 600;
constexpr long long kAccessTokenTtlSeconds = 3600;
constexpr long long kRefreshTokenTtlSeconds = 30LL * 24 * 3600;
constexpr std::size_t kMaxRedirectUris = 10;
constexpr std::size_t kMaxRedirectUriBytes = 512;
constexpr std::size_t kMaxClientNameBytes = 100;

inline std::string sha256_base64url(std::string_view data) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest);
    return base64url_encode(digest, sizeof(digest));
}

// 128 random bits, base64url: unique id of an authorization code.
inline std::string random_id() {
    unsigned char bytes[16];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) throw std::runtime_error("RAND_bytes failed");
    return base64url_encode(bytes, sizeof(bytes));
}

// ---------------------------------------------------------------------------
// Sealed claims
// ---------------------------------------------------------------------------

inline std::optional<std::string> seal_claims(const json& claims) {
    return seal(claims.dump());
}

// seal_claims() under an explicit key instead of MCP_OAUTH_TOKEN_KEY.
inline std::optional<std::string> seal_claims_with(const Key& key, const json& claims) {
    return seal_with(key, claims.dump());
}

// The claims in the opened plaintext `plain` if they have type `typ` and
// (when they have "exp") have not expired.
inline std::optional<json> checked_claims(const std::optional<std::string>& plain, std::string_view typ,
                                          long long now) {
    if (!plain) return std::nullopt;
    json claims = json::parse(*plain, nullptr, false);
    if (!claims.is_object() || claims.value("typ", "") != typ) return std::nullopt;
    if (auto it = claims.find("exp"); it != claims.end() && (!it->is_number_integer() || it->get<long long>() <= now)) {
        return std::nullopt;
    }
    return claims;
}

// The claims of `token` if it was sealed by this server, has type `typ` and
// (when it has "exp") has not expired.
inline std::optional<json> open_claims(const std::string& token, std::string_view typ, long long now) {
    if (token.empty() || token.size() > 8192) return std::nullopt;
    return checked_claims(open(token), typ, now);
}

// open_claims() under an explicit key instead of MCP_OAUTH_TOKEN_KEY.
inline std::optional<json> open_claims_with(const Key& key, const std::string& token, std::string_view typ,
                                            long long now) {
    if (token.empty() || token.size() > 8192) return std::nullopt;
    return checked_claims(open_with(key, token), typ, now);
}

// The subject (claim "s", an object) of access-token claims.
inline std::optional<json> access_token_subject_claim(const std::optional<json>& claims) {
    if (!claims) return std::nullopt;
    auto s = claims->find("s");
    if (s == claims->end() || !s->is_object()) return std::nullopt;
    return *s;
}

// The claims of an access token for `subject` as POST /token issues them
// (issue_tokens below; the public testing helper make_access_token() too).
inline json access_token_claims(const json& subject, const std::string& client_hash, long long expires_at) {
    return {{"typ", "at"}, {"s", subject}, {"c", client_hash}, {"exp", expires_at}};
}

// ---------------------------------------------------------------------------
// Redirect URIs
// ---------------------------------------------------------------------------

// "http://localhost:1234/cb" -> true and "http://localhost/cb" (port removed).
// Loopback redirects of native apps (Claude Code, Hermes) may use any port
// (RFC 8252 7.3), so they are compared without it.
inline bool loopback_http_without_port(const std::string& uri, std::string& out) {
    for (std::string_view host : {"localhost", "127.0.0.1", "[::1]"}) {
        const std::string prefix = "http://" + std::string(host);
        if (uri.rfind(prefix, 0) != 0) continue;
        std::size_t rest = prefix.size();
        if (rest < uri.size() && uri[rest] == ':') {
            std::size_t end = rest + 1;
            while (end < uri.size() && std::isdigit(static_cast<unsigned char>(uri[end]))) ++end;
            if (end == rest + 1) return false;
            rest = end;
        }
        if (rest < uri.size() && uri[rest] != '/' && uri[rest] != '?') return false;
        out = prefix + uri.substr(rest);
        return true;
    }
    return false;
}

// Accepted at registration: https URLs, and http on a loopback host.
// No fragments, no control characters or spaces.
inline bool acceptable_redirect_uri(const std::string& uri) {
    if (uri.empty() || uri.size() > kMaxRedirectUriBytes || uri.find('#') != std::string::npos) return false;
    for (unsigned char c : uri) {
        if (c <= 0x20 || c == 0x7f || c == '"' || c == '<' || c == '>' || c == '\\') return false;
    }
    std::string ignored;
    if (loopback_http_without_port(uri, ignored)) return true;
    constexpr std::string_view kHttps = "https://";
    if (uri.rfind(kHttps, 0) != 0 || uri.size() == kHttps.size()) return false;
    const char first_host_char = uri[kHttps.size()];
    return first_host_char != '/' && first_host_char != '@' && first_host_char != ':';
}

// Exact match against a registered URI (loopback: any port).
inline bool redirect_uri_registered(const std::vector<std::string>& registered, const std::string& uri) {
    std::string uri_np;
    const bool loopback = loopback_http_without_port(uri, uri_np);
    for (const auto& r : registered) {
        if (r == uri) return true;
        std::string r_np;
        if (loopback && loopback_http_without_port(r, r_np) && r_np == uri_np) return true;
    }
    return false;
}

// `uri` with query parameters added (values URL-encoded).
inline std::string add_query(const std::string& uri, const std::vector<std::pair<std::string, std::string>>& params) {
    auto enc = [](std::string_view v) {
        static const char* hex = "0123456789ABCDEF";
        std::string out;
        for (unsigned char c : v) {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
            else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
        }
        return out;
    };
    std::string out = uri;
    char sep = uri.find('?') == std::string::npos ? '?' : '&';
    for (const auto& [k, v] : params) {
        if (v.empty()) continue;
        out += sep + k + "=" + enc(v);
        sep = '&';
    }
    return out;
}

// ---------------------------------------------------------------------------
// Metadata and client registration
// ---------------------------------------------------------------------------

// RFC 8414 document for /.well-known/oauth-authorization-server.
// `scope` is the provider's; `documentation_path` (e.g. "/docs") is
// advertised as service_documentation when not empty.
inline json authorization_server_metadata(const std::string& origin, const std::string& scope,
                                          const std::string& documentation_path = "") {
    json doc = {
        {"issuer", origin},
        {"authorization_endpoint", origin + "/authorize"},
        {"token_endpoint", origin + "/token"},
        {"registration_endpoint", origin + "/register"},
        {"response_types_supported", json::array({"code"})},
        {"grant_types_supported", json::array({"authorization_code", "refresh_token"})},
        {"code_challenge_methods_supported", json::array({"S256"})},
        {"token_endpoint_auth_methods_supported", json::array({"none"})},
        {"scopes_supported", json::array({scope, "offline_access"})},
        {"authorization_response_iss_parameter_supported", true},
        {"client_id_metadata_document_supported", true},
    };
    if (!documentation_path.empty()) doc["service_documentation"] = origin + documentation_path;
    return doc;
}

struct OAuthError {
    std::string error;        // RFC 6749 / 7591 error code
    std::string description;  // shown to developers
};

struct Client {
    std::string name;
    std::vector<std::string> redirect_uris;
};

// POST /register. Returns the registration response (status 201) or an error
// (status 400). The client_id is the sealed registration itself.
inline std::variant<json, OAuthError> register_client(const json& request, long long now) {
    if (!request.is_object()) return OAuthError{"invalid_client_metadata", "Body must be a JSON object."};
    auto uris = request.find("redirect_uris");
    if (uris == request.end() || !uris->is_array() || uris->empty() || uris->size() > kMaxRedirectUris) {
        return OAuthError{"invalid_redirect_uri", "redirect_uris must list 1 to 10 URIs."};
    }
    std::vector<std::string> redirect_uris;
    for (const auto& u : *uris) {
        if (!u.is_string() || !acceptable_redirect_uri(u.get<std::string>())) {
            return OAuthError{"invalid_redirect_uri",
                              "Redirect URIs must be https://, or http:// on localhost / 127.0.0.1 / [::1]."};
        }
        redirect_uris.push_back(u.get<std::string>());
    }
    if (auto m = request.find("token_endpoint_auth_method");
        m != request.end() && (!m->is_string() || m->get<std::string>() != "none")) {
        return OAuthError{"invalid_client_metadata",
                          "Only public clients are supported (token_endpoint_auth_method \"none\")."};
    }
    for (const char* field : {"grant_types", "response_types"}) {
        auto it = request.find(field);
        if (it == request.end()) continue;
        if (!it->is_array()) return OAuthError{"invalid_client_metadata", std::string(field) + " must be an array."};
        for (const auto& v : *it) {
            const std::string s = v.is_string() ? v.get<std::string>() : "";
            if (s != "authorization_code" && s != "refresh_token" && s != "code") {
                return OAuthError{"invalid_client_metadata", "Unsupported value in " + std::string(field) + "."};
            }
        }
    }
    std::string name = request.value("client_name", std::string("MCP client"));
    if (name.empty() || name.size() > kMaxClientNameBytes) name = "MCP client";

    auto client_id = seal_claims({{"typ", "client"}, {"n", name}, {"r", redirect_uris}, {"iat", now}});
    if (!client_id) return OAuthError{"server_error", "MCP_OAUTH_TOKEN_KEY is not configured."};
    return json{
        {"client_id", *client_id},
        {"client_id_issued_at", now},
        {"client_name", name},
        {"redirect_uris", redirect_uris},
        {"grant_types", json::array({"authorization_code", "refresh_token"})},
        {"response_types", json::array({"code"})},
        {"token_endpoint_auth_method", "none"},
    };
}

inline std::optional<Client> find_client(const std::string& client_id, long long now) {
    auto claims = open_claims(client_id, "client", now);
    if (!claims || !claims->contains("r") || !(*claims)["r"].is_array()) return std::nullopt;
    Client c{claims->value("n", "MCP client"), {}};
    for (const auto& r : (*claims)["r"]) {
        if (r.is_string()) c.redirect_uris.push_back(r.get<std::string>());
    }
    return c;
}

// ---------------------------------------------------------------------------
// Authorization request
// ---------------------------------------------------------------------------

struct AuthorizeRequest {
    std::string response_type, client_id, redirect_uri, state, scope, resource;
    std::string code_challenge, code_challenge_method;
};

// Reads the request from a query string or form body (same encoding).
template <typename FieldFn>
AuthorizeRequest parse_authorize_request(FieldFn field) {
    return AuthorizeRequest{field("response_type"), field("client_id"), field("redirect_uri"),
                            field("state"), field("scope"), field("resource"),
                            field("code_challenge"), field("code_challenge_method")};
}

struct AuthorizeCheck {
    std::optional<Client> client;
    // Unknown client or unregistered redirect URI: show `fatal` on the page,
    // never redirect (the redirect target can't be trusted).
    std::string fatal;
    // Anything else wrong: redirect back to the client with this error.
    std::optional<OAuthError> error;
};

inline bool valid_pkce_value(const std::string& v) {
    // RFC 7636: 43-128 characters of [A-Z a-z 0-9 - . _ ~]
    if (v.size() < 43 || v.size() > 128) return false;
    return std::all_of(v.begin(), v.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~';
    });
}

// `resource` (RFC 8707), when sent, must name this server's MCP endpoint.
inline bool resource_matches(const std::string& resource, const std::string& origin) {
    return resource.empty() || resource == origin || resource == origin + "/" ||
           resource == origin + "/mcp" || resource == origin + "/mcp/";
}

// `client` is the client behind r.client_id (find_client, or a CIMD document
// fetched by the caller), std::nullopt if unknown.
inline AuthorizeCheck check_authorize_request(const AuthorizeRequest& r, std::optional<Client> client,
                                              const std::string& origin) {
    AuthorizeCheck check;
    check.client = std::move(client);
    if (!check.client) {
        check.fatal = "Unknown client. Remove the server from your app and add it again.";
        return check;
    }
    if (r.redirect_uri.empty() || !redirect_uri_registered(check.client->redirect_uris, r.redirect_uri)) {
        check.fatal = "The app's return address is not registered for this client.";
        return check;
    }
    if (r.response_type != "code") {
        check.error = OAuthError{"unsupported_response_type", "Only response_type=code is supported."};
    } else if (r.code_challenge_method != "S256" || !valid_pkce_value(r.code_challenge)) {
        check.error = OAuthError{"invalid_request", "PKCE with code_challenge_method=S256 is required."};
    } else if (!resource_matches(r.resource, origin)) {
        check.error = OAuthError{"invalid_target", "The resource parameter does not name this server."};
    } else if (r.state.size() > 1024 || r.scope.size() > 256) {
        check.error = OAuthError{"invalid_request", "state or scope is too long."};
    }
    return check;
}

inline AuthorizeCheck check_authorize_request(const AuthorizeRequest& r, const std::string& origin, long long now) {
    return check_authorize_request(r, find_client(r.client_id, now), origin);
}

// A client_id that names a Client ID Metadata Document (oauth/cimd.hpp checks
// it fully when the user signs in). Sealed client ids are base64url, so they
// never look like this.
inline bool is_url_client_id(const std::string& client_id) {
    return client_id.rfind("https://", 0) == 0 && client_id.size() <= 512;
}

// One-time authorization code for a checked request and the subject the
// provider verified.
inline std::optional<std::string> issue_code(const AuthorizeRequest& r, const json& subject, long long now) {
    return seal_claims({
        {"typ", "code"}, {"s", subject},
        {"c", sha256_base64url(r.client_id)}, {"r", r.redirect_uri},
        {"cc", r.code_challenge}, {"exp", now + kCodeTtlSeconds},
        {"j", random_id()},
    });
}

// ---------------------------------------------------------------------------
// Token endpoint
// ---------------------------------------------------------------------------

// Remembers used authorization codes until they expire, so each works once.
class CodeReplayGuard {
public:
    static CodeReplayGuard& instance() {
        static CodeReplayGuard guard;
        return guard;
    }
    // False if `id` was already used.
    bool use(const std::string& id, long long expires_at, long long now) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase_if(used_, [now](const auto& kv) { return kv.second <= now; });
        return used_.emplace(id, expires_at).second;
    }
private:
    std::mutex mutex_;
    std::unordered_map<std::string, long long> used_;
};

struct TokenResponse {
    http::status status = http::status::ok;
    json body;
};

inline TokenResponse token_error(std::string error, std::string description,
                                 http::status status = http::status::bad_request) {
    return {status, {{"error", std::move(error)}, {"error_description", std::move(description)}}};
}

inline TokenResponse issue_tokens(const json& subject, const std::string& client_hash,
                                  const std::string& scope, long long now) {
    if (!subject.is_object()) return token_error("invalid_grant", "The grant carries no sign-in.");
    auto access = seal_claims(access_token_claims(subject, client_hash, now + kAccessTokenTtlSeconds));
    auto refresh = seal_claims({{"typ", "rt"}, {"s", subject}, {"c", client_hash},
                                {"exp", now + kRefreshTokenTtlSeconds}});
    if (!access || !refresh) return token_error("server_error", "MCP_OAUTH_TOKEN_KEY is not configured.",
                                                http::status::internal_server_error);
    return {http::status::ok, {
        {"access_token", *access}, {"token_type", "Bearer"}, {"expires_in", kAccessTokenTtlSeconds},
        {"refresh_token", *refresh}, {"scope", scope},
    }};
}

inline json subject_claim(const json& claims) {
    auto it = claims.find("s");
    return it == claims.end() ? json() : *it;
}

// POST /token. `field` reads the form body; `client_id` comes from the body
// or from HTTP Basic auth (public clients: no secret). `scope` is the
// provider's, echoed in the token response.
// `accept_subject` (optional, OAuthProvider::accept_subject) refuses grants
// whose subject the provider no longer accepts.
template <typename FieldFn>
TokenResponse token_endpoint(FieldFn field, const std::string& client_id, const std::string& scope, long long now,
                             const std::function<bool(const json&)>& accept_subject = nullptr) {
    const std::string grant = field("grant_type");
    if (client_id.empty()) return token_error("invalid_client", "client_id is required.", http::status::unauthorized);
    // URL client ids were checked at /authorize; codes and refresh tokens are
    // bound to the client_id below either way.
    if (!is_url_client_id(client_id) && !find_client(client_id, now)) {
        return token_error("invalid_client", "Unknown client.", http::status::unauthorized);
    }
    const std::string client_hash = sha256_base64url(client_id);
    auto issue = [&](const json& subject) {
        if (accept_subject && subject.is_object() && !accept_subject(subject)) {
            return token_error("invalid_grant", "This sign-in is no longer valid. Sign in again.");
        }
        return issue_tokens(subject, client_hash, scope, now);
    };

    if (grant == "authorization_code") {
        auto code = open_claims(field("code"), "code", now);
        if (!code || code->value("c", "") != client_hash) {
            return token_error("invalid_grant", "The code is invalid, expired or for another client.");
        }
        if (code->value("r", "") != field("redirect_uri")) {
            return token_error("invalid_grant", "redirect_uri does not match the authorization request.");
        }
        const std::string verifier = field("code_verifier");
        if (!valid_pkce_value(verifier) || sha256_base64url(verifier) != code->value("cc", "")) {
            return token_error("invalid_grant", "PKCE verification failed.");
        }
        if (!CodeReplayGuard::instance().use(code->value("j", ""), code->value("exp", 0LL), now)) {
            return token_error("invalid_grant", "The code was already used.");
        }
        return issue(subject_claim(*code));
    }
    if (grant == "refresh_token") {
        auto refresh = open_claims(field("refresh_token"), "rt", now);
        if (!refresh || refresh->value("c", "") != client_hash) {
            return token_error("invalid_grant", "The refresh token is invalid, expired or for another client.");
        }
        return issue(subject_claim(*refresh));
    }
    return token_error("unsupported_grant_type", "Use authorization_code or refresh_token.");
}

} // namespace mcp_oauth

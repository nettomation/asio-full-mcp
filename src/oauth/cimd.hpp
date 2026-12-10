// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/https_client.hpp"
#include "protocol.hpp"

// ============================================================================
// Client ID Metadata Documents (CIMD, MCP authorization spec 2025-11-25)
//
// Instead of registering first (POST /register), a client may use an https
// URL as its client_id. The URL serves a JSON document describing the client
// (name, redirect URIs), hosted by the client's vendor - e.g. Hermes uses
// https://nousresearch.github.io/hermes-agent/docs/oauth/client-metadata.json.
// The sign-in page then shows the vendor's domain, which the client can't
// fake, instead of a self-declared name.
//
// Fetching a URL that a stranger chose is an SSRF risk, so the fetch is
// strict: https on port 443 only, no redirects, public IP addresses only
// (checked on the resolved addresses that are then connected to, so DNS
// can't swap in a private one), 8 KB size limit, short deadlines. Results
// (also failures) are cached briefly.
// ============================================================================

namespace mcp_oauth {

constexpr std::size_t kMaxCimdUrlBytes = 512;
constexpr std::size_t kMaxCimdDocumentBytes = 8192;
constexpr std::chrono::seconds kCimdTimeout{5};
constexpr std::chrono::seconds kCimdCacheTtl{300};
constexpr std::chrono::seconds kCimdFailureTtl{60};

struct CimdUrl {
    std::string host;
    std::string target;  // path + query
};

// A client_id that is a CIMD URL: https://host[:443]/<non-empty path>, no
// userinfo, fragment, or dot segments. std::nullopt for anything else
// (including the sealed client ids from POST /register).
inline std::optional<CimdUrl> parse_cimd_url(const std::string& url) {
    constexpr std::string_view kHttps = "https://";
    if (url.size() > kMaxCimdUrlBytes || url.rfind(kHttps, 0) != 0) return std::nullopt;
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f || c == '#' || c == '\\' || c == '"' || c == '<' || c == '>') return std::nullopt;
    }
    const auto slash = url.find('/', kHttps.size());
    if (slash == std::string::npos || slash + 1 >= url.size()) return std::nullopt;  // needs a path
    std::string authority = url.substr(kHttps.size(), slash - kHttps.size());
    if (authority.empty() || authority.find('@') != std::string::npos) return std::nullopt;
    if (auto colon = authority.find(':'); colon != std::string::npos) {
        if (authority.substr(colon + 1) != "443") return std::nullopt;
        authority = authority.substr(0, colon);
    }
    for (unsigned char c : authority) {
        if (!(std::isalnum(c) || c == '.' || c == '-')) return std::nullopt;  // host names only, no IP literals of v6
    }
    const std::string target = url.substr(slash);
    if (target.find("/./") != std::string::npos || target.find("/../") != std::string::npos) return std::nullopt;
    return CimdUrl{authority, target};
}

inline bool is_cimd_client_id(const std::string& client_id) {
    return parse_cimd_url(client_id).has_value();
}

// Only addresses on the public internet may be fetched.
inline bool is_public_address(const net::ip::address& a) {
    if (a.is_unspecified() || a.is_loopback() || a.is_multicast()) return false;
    if (a.is_v4()) {
        const auto b = a.to_v4().to_bytes();
        if (b[0] == 0 || b[0] == 10 || b[0] == 127) return false;
        if (b[0] == 100 && (b[1] & 0xC0) == 64) return false;    // 100.64/10 carrier-grade NAT
        if (b[0] == 169 && b[1] == 254) return false;            // link-local (cloud metadata)
        if (b[0] == 172 && (b[1] & 0xF0) == 16) return false;    // 172.16/12
        if (b[0] == 192 && b[1] == 168) return false;            // 192.168/16
        if (b[0] == 192 && b[1] == 0 && (b[2] == 0 || b[2] == 2)) return false;
        if (b[0] == 198 && (b[1] & 0xFE) == 18) return false;    // 198.18/15 benchmarking
        if (b[0] >= 224) return false;                           // multicast, reserved, broadcast
        return true;
    }
    const auto v6 = a.to_v6();
    if (v6.is_v4_mapped()) return is_public_address(net::ip::make_address_v4(net::ip::v4_mapped, v6));
    if (v6.is_link_local() || v6.is_site_local()) return false;
    const auto b = v6.to_bytes();
    if ((b[0] & 0xFE) == 0xFC) return false;  // fc00::/7 unique local
    return true;
}

// Checks a fetched document: its client_id must be exactly the URL it came
// from, redirect URIs follow the same rules as for registration, and only
// public clients are supported.
inline std::variant<Client, std::string> client_from_cimd_document(const std::string& url, const std::string& body) {
    json doc = json::parse(body, nullptr, false);
    if (!doc.is_object()) return std::string("the client metadata is not a JSON object");
    if (doc.value("client_id", std::string()) != url) return std::string("client_id in the document does not match its URL");
    if (auto m = doc.find("token_endpoint_auth_method");
        m != doc.end() && (!m->is_string() || m->get<std::string>() != "none")) {
        return std::string("only public clients (token_endpoint_auth_method \"none\") are supported");
    }
    auto uris = doc.find("redirect_uris");
    if (uris == doc.end() || !uris->is_array() || uris->empty() || uris->size() > kMaxRedirectUris) {
        return std::string("redirect_uris must list 1 to 10 URIs");
    }
    Client client;
    for (const auto& u : *uris) {
        if (!u.is_string() || !acceptable_redirect_uri(u.get<std::string>())) {
            return std::string("a redirect URI is not https or loopback http");
        }
        client.redirect_uris.push_back(u.get<std::string>());
    }
    client.name = doc.value("client_name", std::string());
    if (client.name.empty() || client.name.size() > kMaxClientNameBytes) client.name = "MCP client";
    return client;
}

// GET the document (or throw). Public addresses only, no proxy, no redirects.
inline net::awaitable<std::string> fetch_cimd_document(const CimdUrl& url) {
    auto executor = co_await net::this_coro::executor;
    tcp::resolver resolver(executor);
    beast::ssl_stream<beast::tcp_stream> stream(executor, https_client::client_tls_context());
    auto& tcp = beast::get_lowest_layer(stream);

    tcp.expires_after(kCimdTimeout);
    auto resolved = co_await resolver.async_resolve(url.host, "443", net::use_awaitable);
    std::vector<tcp::endpoint> allowed;
    for (const auto& entry : resolved) {
        if (is_public_address(entry.endpoint().address())) allowed.push_back(entry.endpoint());
    }
    if (allowed.empty()) throw std::runtime_error("the host does not resolve to a public address");
    co_await tcp.async_connect(allowed, net::use_awaitable);

    if (!SSL_set_tlsext_host_name(stream.native_handle(), url.host.c_str())) {
        throw std::runtime_error("failed to set TLS SNI hostname");
    }
    stream.set_verify_callback(ssl::host_name_verification(url.host));
    tcp.expires_after(kCimdTimeout);
    co_await stream.async_handshake(ssl::stream_base::client, net::use_awaitable);

    http::request<http::empty_body> req{http::verb::get, url.target, 11};
    req.set(http::field::host, url.host);
    req.set(http::field::user_agent, "asio-full-mcp-oauth/1.0");
    req.set(http::field::accept, "application/json");
    tcp.expires_after(kCimdTimeout);
    co_await http::async_write(stream, req, net::use_awaitable);

    // Status first: an error page may be larger than a metadata document.
    // Beast checks body_limit against Content-Length already while parsing
    // the header, so the header is read with a loose limit and the size is
    // checked by hand.
    beast::flat_buffer buffer;
    http::response_parser<http::string_body> parser;
    parser.body_limit(1024 * 1024);
    co_await http::async_read_header(stream, buffer, parser, net::use_awaitable);
    const auto status = parser.get().result_int();
    if (status != 200) throw std::runtime_error("HTTP " + std::to_string(status));  // redirects too
    if (parser.content_length() && *parser.content_length() > kMaxCimdDocumentBytes) {
        throw std::runtime_error("document larger than 8 KB");
    }
    co_await http::async_read(stream, buffer, parser, net::use_awaitable);
    if (parser.get().body().size() > kMaxCimdDocumentBytes) throw std::runtime_error("document larger than 8 KB");

    tcp.expires_after(std::chrono::seconds(2));
    beast::error_code ec;
    co_await stream.async_shutdown(net::redirect_error(net::use_awaitable, ec));
    co_return parser.release().body();
}

using CimdFetcher = std::function<net::awaitable<std::string>(const CimdUrl&)>;

// The document fetcher. Replaceable, so tests run without the internet.
inline CimdFetcher& cimd_fetcher() {
    static CimdFetcher fetcher = fetch_cimd_document;
    return fetcher;
}

// Recently fetched documents (and failures), keyed by URL.
class CimdCache {
public:
    using Clock = std::chrono::steady_clock;
    struct Entry {
        std::optional<Client> client;
        std::string error;
        Clock::time_point expires_at;
    };
    static CimdCache& instance() {
        static CimdCache cache;
        return cache;
    }
    std::optional<Entry> get(const std::string& url, Clock::time_point now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(url);
        if (it == entries_.end() || now >= it->second.expires_at) return std::nullopt;
        return it->second;
    }
    void put(const std::string& url, Entry entry, Clock::time_point now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase_if(entries_, [now](const auto& kv) { return now >= kv.second.expires_at; });
        if (entries_.size() >= 1000) entries_.clear();  // bounded memory under abuse
        entries_[url] = std::move(entry);
    }
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
    }
private:
    std::mutex mutex_;
    std::unordered_map<std::string, Entry> entries_;
};

// The client behind a CIMD client_id, or why it can't be used.
inline net::awaitable<std::variant<Client, std::string>> resolve_cimd_client(const std::string& client_id) {
    auto url = parse_cimd_url(client_id);
    if (!url) co_return std::string("the client_id is not a valid https URL");
    auto& cache = CimdCache::instance();
    if (auto hit = cache.get(client_id)) {
        if (hit->client) co_return *hit->client;
        co_return hit->error;
    }
    std::variant<Client, std::string> result = std::string();
    try {
        result = client_from_cimd_document(client_id, co_await cimd_fetcher()(*url));
    } catch (const std::exception& e) {
        result = "could not load it (" + https_client::describe(e) + ")";
    }
    const auto now = CimdCache::Clock::now();
    if (auto* client = std::get_if<Client>(&result)) {
        cache.put(client_id, {*client, "", now + kCimdCacheTtl}, now);
    } else {
        cache.put(client_id, {std::nullopt, std::get<std::string>(result), now + kCimdFailureTtl}, now);
    }
    co_return result;
}

} // namespace mcp_oauth

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "oauth/server.hpp"  // internal: the OAuth server
#include "oauth/cimd.hpp"

// Client ID Metadata Documents (oauth/cimd.hpp): URL rules, the public-address
// filter against SSRF, document checks, caching, and the sign-in flow with a
// URL client_id. The fetcher and the sign-in provider are fakes: no network.

using namespace mcp_oauth;
using asio_full_mcp::testing::oauth::kRedirect;
using asio_full_mcp::testing::oauth::kVerifier;
using asio_full_mcp::testing::oauth::kChallenge;

namespace {

const std::string kClientUrl = "https://app.example/oauth/client.json";

std::string document(const std::string& client_id = kClientUrl, json redirects = json::array({kRedirect})) {
    return json{{"client_id", client_id}, {"client_name", "Example App"}, {"redirect_uris", redirects},
                {"token_endpoint_auth_method", "none"}}.dump();
}

template <typename T>
T run(net::awaitable<T> aw) {
    net::io_context ioc;
    std::optional<T> out;
    net::co_spawn(ioc, std::move(aw), [&](std::exception_ptr e, T v) {
        if (e) std::rethrow_exception(e);
        out = std::move(v);
    });
    ioc.run();
    return std::move(*out);
}

// Replaces the fetcher; counts fetches. A URL ending in "fail" throws.
struct FakeFetcher {
    CimdFetcher saved = cimd_fetcher();
    std::shared_ptr<int> count = std::make_shared<int>(0);
    explicit FakeFetcher(std::string body = document()) {
        CimdCache::instance().clear();
        cimd_fetcher() = [count = count, body](const CimdUrl& url) -> net::awaitable<std::string> {
            ++*count;
            if (url.target.ends_with("fail")) throw std::runtime_error("HTTP 404");
            co_return body;
        };
    }
    ~FakeFetcher() {
        cimd_fetcher() = saved;
        CimdCache::instance().clear();
    }
};

} // namespace

TEST_CASE("CIMD: which client_ids are metadata URLs") {
    auto u = parse_cimd_url("https://app.example/oauth/client.json?v=2");
    REQUIRE(u.has_value());
    REQUIRE_EQ(u->host, std::string("app.example"));
    REQUIRE_EQ(u->target, std::string("/oauth/client.json?v=2"));
    REQUIRE(parse_cimd_url("https://app.example:443/c.json").has_value());

    REQUIRE_FALSE(parse_cimd_url("https://app.example").has_value());          // no path
    REQUIRE_FALSE(parse_cimd_url("https://app.example/").has_value());
    REQUIRE_FALSE(parse_cimd_url("http://app.example/c.json").has_value());    // not https
    REQUIRE_FALSE(parse_cimd_url("https://app.example:8443/c.json").has_value());
    REQUIRE_FALSE(parse_cimd_url("https://user@app.example/c.json").has_value());
    REQUIRE_FALSE(parse_cimd_url("https://app.example/c.json#x").has_value());
    REQUIRE_FALSE(parse_cimd_url("https://app.example/a/../c.json").has_value());
    REQUIRE_FALSE(parse_cimd_url("https://[::1]/c.json").has_value());
    REQUIRE_FALSE(parse_cimd_url("https://app.example/" + std::string(600, 'a')).has_value());
    REQUIRE_FALSE(parse_cimd_url("sealed-client-id_base64url").has_value());
}

TEST_CASE("CIMD: only public addresses are fetched") {
    for (const char* ok : {"93.184.216.34", "1.1.1.1", "2606:4700::1111"}) {
        REQUIRE(is_public_address(net::ip::make_address(ok)));
    }
    for (const char* bad : {"127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.255", "192.168.1.1",
                            "169.254.169.254", "100.64.0.1", "0.0.0.0", "224.0.0.1", "255.255.255.255",
                            "::1", "::", "fe80::1", "fd00::1", "::ffff:127.0.0.1", "::ffff:10.0.0.1"}) {
        REQUIRE_FALSE(is_public_address(net::ip::make_address(bad)));
    }
    REQUIRE(is_public_address(net::ip::make_address("172.32.0.1")));  // just outside 172.16/12
}

TEST_CASE("CIMD: document checks") {
    auto ok = client_from_cimd_document(kClientUrl, document());
    REQUIRE(std::holds_alternative<Client>(ok));
    REQUIRE_EQ(std::get<Client>(ok).name, std::string("Example App"));
    REQUIRE_EQ(std::get<Client>(ok).redirect_uris.size(), std::size_t(1));

    auto error = [](const std::string& body) {
        auto r = client_from_cimd_document(kClientUrl, body);
        return std::holds_alternative<std::string>(r);
    };
    REQUIRE(error("not json"));
    REQUIRE(error(document("https://other.example/client.json")));         // must name its own URL
    REQUIRE(error(document(kClientUrl, json::array({"http://evil.example/cb"}))));
    REQUIRE(error(document(kClientUrl, json::array())));
    REQUIRE(error(json{{"client_id", kClientUrl}, {"redirect_uris", {kRedirect}},
                       {"token_endpoint_auth_method", "private_key_jwt"}}.dump()));
}

TEST_CASE("CIMD: documents and failures are cached") {
    FakeFetcher fetcher;
    REQUIRE(std::holds_alternative<Client>(run(resolve_cimd_client(kClientUrl))));
    REQUIRE(std::holds_alternative<Client>(run(resolve_cimd_client(kClientUrl))));
    REQUIRE_EQ(*fetcher.count, 1);

    auto failed = run(resolve_cimd_client("https://app.example/fail"));
    REQUIRE(std::get<std::string>(failed).find("HTTP 404") != std::string::npos);
    run(resolve_cimd_client("https://app.example/fail"));
    REQUIRE_EQ(*fetcher.count, 2);
}

TEST_CASE("CIMD: advertised in the authorization server metadata") {
    REQUIRE(authorization_server_metadata("https://srv.example", "s")["client_id_metadata_document_supported"].get<bool>());
}

TEST_CASE("Integration/CIMD: sign in with a URL client_id, no registration") {
    asio_full_mcp::testing::oauth::TestKey key('e');
    FakeFetcher fetcher;
    asio_full_mcp::testing::oauth::LoopbackServer server(asio_full_mcp::testing::oauth::make_state([](McpServerState& state) {
        enable_oauth_server(state, asio_full_mcp::testing::oauth::fake_provider());
    }));
    const std::vector<std::pair<std::string, std::string>> params = {
        {"response_type", "code"}, {"client_id", kClientUrl}, {"redirect_uri", kRedirect}, {"state", "s"},
        {"code_challenge", kChallenge}, {"code_challenge_method", "S256"}};

    // The page names the domain that hosts the client's metadata, and where it returns to.
    auto page = server.request(http::verb::get, add_query("/authorize", params));
    REQUIRE_EQ(page.result(), http::status::ok);
    REQUIRE(page.body().find("Example App</b> (app.example)") != std::string::npos);
    REQUIRE(page.body().find("sent to <b>127.0.0.1:9999</b>") != std::string::npos);

    // A metadata URL that can't be loaded: error page, no redirect.
    auto broken = params;
    broken[1].second = "https://app.example/fail";
    auto bad = server.request(http::verb::get, add_query("/authorize", broken));
    REQUIRE_EQ(bad.result(), http::status::bad_request);
    REQUIRE(bad.find(http::field::location) == bad.end());
    REQUIRE(bad.body().find("HTTP 404") != std::string::npos);

    auto signin = params;
    signin.push_back({"user", "alice"});
    signin.push_back({"pin", "1234"});
    auto redirected = server.post_form("/authorize", signin);
    REQUIRE_EQ(redirected.result(), http::status::found);
    const std::string code = asio_full_mcp::testing::oauth::code_from(redirected);

    // The code is bound to this client_id.
    auto exchange = [&](const std::string& client_id) {
        return server.post_form("/token", {{"grant_type", "authorization_code"}, {"code", code},
            {"redirect_uri", kRedirect}, {"client_id", client_id}, {"code_verifier", kVerifier}});
    };
    REQUIRE_EQ(exchange("https://other.example/client.json").result(), http::status::bad_request);
    auto tokens = exchange(kClientUrl);
    REQUIRE_EQ(tokens.result(), http::status::ok);
    REQUIRE(subject_from_access_token(json::parse(tokens.body())["access_token"].get<std::string>(),
                                      now_seconds()).has_value());
}

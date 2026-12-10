// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/oauth_test_helpers.hpp"
#include "oauth/server.hpp"  // internal: seal_claims() for test tokens

// The core OAuth server with a plugin's provider (asio_full_mcp/oauth_provider.hpp): the
// sign-in form comes from the provider's fields, verify() decides (ok,
// rejected, unavailable), the provider's scope is advertised and granted,
// and the subject verify() returned reaches the tool handler. The provider
// is a fake: no network.

using namespace asio_full_mcp::testing::oauth;

namespace {

// A server with only the fake provider and a "whoami" tool that returns
// signed_in_subject(ctx).
std::shared_ptr<McpServerState> fake_server() {
    return make_state([](McpServerState& state) {
        mcp_oauth::enable_oauth_server(state, fake_provider());
        state.tools.register_tool({
            .name = "whoami",
            .description = "Returns the signed-in subject.",
            .input_schema = {{"type", "object"}, {"properties", json::object()}},
            .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
                auto subject = mcp_oauth::signed_in_subject(ctx);
                co_return ToolRegistry::make_text_result(subject ? subject->dump() : "none", !subject);
            },
        });
    });
}

std::vector<std::pair<std::string, std::string>> with_login(std::vector<std::pair<std::string, std::string>> fields,
                                                            const std::string& user, const std::string& pin) {
    fields.push_back({"user", user});
    fields.push_back({"pin", pin});
    return fields;
}

} // namespace

TEST_CASE("OAuthServer: the provider's scope and name are advertised") {
    TestKey key;
    LoopbackServer server(fake_server());

    auto unauth = server.post_mcp(kInitialize, "");
    REQUIRE_EQ(unauth.result(), http::status::unauthorized);
    REQUIRE(header(unauth, "WWW-Authenticate").find("scope=\"fake-scope\"") != std::string::npos);

    json prm = json::parse(server.request(http::verb::get, "/.well-known/oauth-protected-resource").body());
    REQUIRE_EQ(prm["scopes_supported"][0].get<std::string>(), std::string("fake-scope"));
    REQUIRE_EQ(prm["resource_name"].get<std::string>(), std::string("Fake Service"));

    json as = json::parse(server.request(http::verb::get, "/.well-known/oauth-authorization-server").body());
    REQUIRE_EQ(as["scopes_supported"][0].get<std::string>(), std::string("fake-scope"));
    REQUIRE_FALSE(as.contains("service_documentation"));  // the fake has no documentation_path
    // No plugin pages besides the OAuth endpoints.
    REQUIRE_EQ(server.request(http::verb::get, "/").result(), http::status::not_found);
}

TEST_CASE("OAuthServer: sign-in page shows the provider's fields and texts") {
    TestKey key;
    LoopbackServer server(fake_server());
    const std::string client_id = server.register_client(kRedirect, "Test <App>");

    auto page = server.request(http::verb::get, authorize_url(authorize_fields(client_id)));
    REQUIRE_EQ(page.result(), http::status::ok);
    const std::string& html = page.body();
    REQUIRE(html.find("<h2>Fake Service</h2>") != std::string::npos);
    REQUIRE(html.find("<b>Test &lt;App&gt;</b> (127.0.0.1:9999) wants to connect to your fake account.") !=
            std::string::npos);
    REQUIRE(html.find("<label>User name</label><input type=\"text\" name=\"user\" autocomplete=\"username\" required>") !=
            std::string::npos);
    REQUIRE(html.find("name=\"pin\"") != std::string::npos);
    REQUIRE(html.find("<p class=\"muted\">Four digits.</p>") != std::string::npos);
    REQUIRE(html.find("name=\"password\"") == std::string::npos);  // only the provider's own fields
}

TEST_CASE("OAuthServer: verify rejected, unavailable, custom message, invalid subject") {
    TestKey key;
    LoopbackServer server(fake_server());
    const std::string client_id = server.register_client();
    const auto fields = authorize_fields(client_id);

    auto rejected = server.post_form("/authorize", with_login(fields, "alice", "wrong"));
    REQUIRE_EQ(rejected.result(), http::status::bad_request);
    REQUIRE(rejected.body().find("Fake rejected.") != std::string::npos);
    REQUIRE(rejected.find(http::field::location) == rejected.end());

    auto down = server.post_form("/authorize", with_login(fields, "alice", "down"));
    REQUIRE_EQ(down.result(), http::status::service_unavailable);
    REQUIRE(down.body().find("Fake unavailable.") != std::string::npos);

    auto custom = server.post_form("/authorize", with_login(fields, "alice", "custom"));
    REQUIRE_EQ(custom.result(), http::status::bad_request);
    REQUIRE(custom.body().find("Locked &lt;x&gt;.") != std::string::npos);  // escaped
    REQUIRE(custom.body().find("Fake rejected.") == std::string::npos);

    // ok with a subject that is not a JSON object: refused, no code.
    auto bad_subject = server.post_form("/authorize", with_login(fields, "alice", "nobj"));
    REQUIRE_EQ(bad_subject.result(), http::status::service_unavailable);
    REQUIRE(bad_subject.find(http::field::location) == bad_subject.end());
}

TEST_CASE("OAuthServer: empty or too long fields never reach verify") {
    TestKey key;
    LoopbackServer server(fake_server());
    const std::string client_id = server.register_client();
    const auto fields = authorize_fields(client_id);

    auto empty = server.post_form("/authorize", with_login(fields, "", "1234"));
    REQUIRE_EQ(empty.result(), http::status::bad_request);
    REQUIRE(empty.body().find("Please fill in every field.") != std::string::npos);  // core default text

    auto too_long = server.post_form("/authorize", with_login(fields, "alice", "123456789"));  // max 8
    REQUIRE_EQ(too_long.result(), http::status::bad_request);
    REQUIRE(too_long.body().find("An entry is too long.") != std::string::npos);
}

TEST_CASE("OAuthServer: the verified subject reaches the tool call, also after refresh") {
    TestKey key;
    LoopbackServer server(fake_server());
    const std::string client_id = server.register_client();

    auto signed_in = server.post_form("/authorize", with_login(authorize_fields(client_id), "alice", "1234"));
    REQUIRE_EQ(signed_in.result(), http::status::found);
    const std::string code = code_from(signed_in);
    REQUIRE_FALSE(code.empty());

    auto tokens = server.post_form("/token", {{"grant_type", "authorization_code"}, {"code", code},
        {"redirect_uri", kRedirect}, {"client_id", client_id}, {"code_verifier", kVerifier}});
    REQUIRE_EQ(tokens.result(), http::status::ok);
    json t = json::parse(tokens.body());
    REQUIRE_EQ(t["scope"].get<std::string>(), std::string("fake-scope"));

    auto whoami = [&](const std::string& access) {
        auto init = server.post_mcp(kInitialize, access);
        REQUIRE_EQ(init.result(), http::status::ok);
        auto call = server.post_mcp({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
                                     {"params", {{"name", "whoami"}, {"arguments", json::object()}}}},
                                    access, header(init, "Mcp-Session-Id"));
        REQUIRE_EQ(call.result(), http::status::ok);
        json body = json::parse(call.body());
        return json::parse(body["result"]["content"][0]["text"].get<std::string>());
    };
    const json expected = {{"user", "alice"}, {"tier", 2}};
    REQUIRE(whoami(t["access_token"].get<std::string>()) == expected);

    auto renewed = server.post_form("/token", {{"grant_type", "refresh_token"},
        {"refresh_token", t["refresh_token"].get<std::string>()}, {"client_id", client_id}});
    REQUIRE_EQ(renewed.result(), http::status::ok);
    REQUIRE(whoami(json::parse(renewed.body())["access_token"].get<std::string>()) == expected);
}

TEST_CASE("OAuthServer: signed_in_subject is empty without a valid token") {
    TestKey key;
    ShutdownCoordinator shutdown;
    REQUIRE_FALSE(mcp_oauth::signed_in_subject(ToolContext(1, shutdown)).has_value());
    REQUIRE_FALSE(mcp_oauth::signed_in_subject(ToolContext(1, shutdown, nullptr, "", "garbage")).has_value());
}

TEST_CASE("OAuthServer: a provider needs scope, fields and verify") {
    McpServerState state;
    auto incomplete = fake_provider();
    incomplete.verify = nullptr;
    bool threw = false;
    try {
        mcp_oauth::enable_oauth_server(state, incomplete);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    REQUIRE(threw);
    REQUIRE_FALSE(state.mcp_auth.has_value());
}

// Core part of the one-click demo (OAuthProvider::demo, accept_subject):
// generic, any provider can offer it.
TEST_CASE("OAuthServer: optional demo sign-in hook and subject check") {
    TestKey key;
    auto state = make_state([](McpServerState& st) {
        auto p = fake_provider();
        p.texts.demo_button_label = "Play around";
        p.demo = mcp_oauth::DemoSignIn{[] { return true; },
                                       [](const std::string& id) { return json{{"demo", id}}; }};
        p.accept_subject = [](const json& s) { return !s.contains("demo") || s["demo"].is_string(); };
        mcp_oauth::enable_oauth_server(st, std::move(p));
    });
    LoopbackServer server(state);
    const std::string client_id = server.register_client();
    auto page = server.request(http::verb::get, authorize_url(authorize_fields(client_id)));
    REQUIRE(page.body().find("Play around</button>") != std::string::npos);

    auto fields = authorize_fields(client_id);
    fields.push_back({"demo", "1"});  // no user/pin: the form fields are not needed
    auto signed_in = server.post_form("/authorize", fields);
    REQUIRE_EQ(signed_in.result(), http::status::found);
    auto tokens = server.post_form("/token", {{"grant_type", "authorization_code"}, {"code", code_from(signed_in)},
        {"redirect_uri", kRedirect}, {"client_id", client_id}, {"code_verifier", kVerifier}});
    json t = json::parse(tokens.body());
    auto subject = mcp_oauth::subject_from_access_token(t["access_token"].get<std::string>(), mcp_oauth::now_seconds());
    REQUIRE(subject.has_value());
    json sub = *subject;
    REQUIRE_EQ(sub["demo"].get<std::string>().size(), std::size_t(22));
    REQUIRE_EQ(server.post_mcp(kInitialize, t["access_token"].get<std::string>()).result(), http::status::ok);

    // A subject the provider refuses: 401 at /mcp.
    const std::string refused = *mcp_oauth::seal_claims({{"typ", "at"}, {"s", {{"demo", 5}}}, {"c", "x"},
                                                         {"exp", mcp_oauth::now_seconds() + 600}});
    REQUIRE_EQ(server.post_mcp(kInitialize, refused).result(), http::status::unauthorized);

    // Without the hook there is no button and demo=1 is refused.
    LoopbackServer plain(make_state([](McpServerState& s) { mcp_oauth::enable_oauth_server(s, fake_provider()); }));
    const std::string plain_client = plain.register_client();
    REQUIRE(plain.request(http::verb::get, authorize_url(authorize_fields(plain_client))).body().find("name=\"demo\"") ==
            std::string::npos);
    auto plain_fields = authorize_fields(plain_client);
    plain_fields.push_back({"demo", "1"});
    REQUIRE_EQ(plain.post_form("/authorize", plain_fields).result(), http::status::bad_request);
}

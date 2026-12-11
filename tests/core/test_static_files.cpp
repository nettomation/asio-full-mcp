// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/static_files.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/http_listener.hpp"
#include "asio_full_mcp/testing/test_env.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"

#include <atomic>
#include <fstream>
#include <thread>

// Static files from a folder on disk (static_files.hpp): the path guard,
// content types, caching headers and the in-memory cache, and how the HTTP
// transport serves a mounted folder next to /mcp and other routes.

namespace {

namespace fs = std::filesystem;
using asio_full_mcp::StaticFileOptions;

void write_file(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << content;
}

// A fresh folder tree, removed again at the end of the test:
//   <base>/secret.txt            outside the served folder
//   <base>/www/index.html, site.css, app.js, data.json, logo.png, noext,
//              .env, .git/config, docs/index.html, empty/ (no index.html)
struct StaticTree {
    fs::path base;
    fs::path www;

    StaticTree() {
        static std::atomic<int> counter{0};
        base = fs::temp_directory_path() /
               ("asio_full_mcp_static_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
                std::to_string(counter++));
        www = base / "www";
        write_file(base / "secret.txt", "SECRET-OUTSIDE");
        write_file(www / "index.html", "<!doctype html><title>Home</title>");
        write_file(www / "site.css", "body{color:red}");
        write_file(www / "app.js", "console.log(1)");
        write_file(www / "data.json", "{}");
        write_file(www / "logo.png", std::string("\x89PNG", 4));
        write_file(www / "noext", "x");
        write_file(www / ".env", "SECRET-DOTENV");
        write_file(www / ".git" / "config", "SECRET-GIT");
        write_file(www / "docs" / "index.html", "<p>docs</p>");
        fs::create_directories(www / "empty");
    }
    ~StaticTree() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }
};

struct StaticTestServer {
    std::shared_ptr<McpServerState> state;
    net::io_context ioc{1};
    tcp::acceptor acceptor{ioc, tcp::endpoint{net::ip::make_address("127.0.0.1"), 0}};
    std::thread thread;

    explicit StaticTestServer(std::shared_ptr<McpServerState> s) : state(std::move(s)) {
        net::co_spawn(ioc, listen_loop(acceptor, *state, nullptr), net::detached);
        thread = std::thread([this] { ioc.run(); });
    }
    ~StaticTestServer() {
        state->shutdown.initiate_shutdown();
        net::post(ioc, [this] { boost::system::error_code ec; acceptor.close(ec); });
        state->shutdown.force_close_remaining();
        ioc.stop();
        thread.join();
    }

    http::response<http::string_body> request(http::verb verb, const std::string& target,
                                              std::vector<std::pair<std::string, std::string>> headers = {},
                                              const std::string& body = "") {
        net::io_context cioc;
        beast::tcp_stream stream(cioc);
        stream.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), acceptor.local_endpoint().port()});
        http::request<http::string_body> req{verb, target, 11};
        req.set(http::field::host, "127.0.0.1");
        req.keep_alive(false);
        for (const auto& [k, v] : headers) req.set(k, v);
        if (!body.empty()) {
            req.set(http::field::content_type, "application/json");
            req.set(http::field::accept, "application/json, text/event-stream");
            req.body() = body;
            req.prepare_payload();
        }
        http::write(stream, req);
        beast::flat_buffer buffer;
        http::response<http::string_body> res;
        http::read(stream, buffer, res);
        return res;
    }

    // HEAD: the response header, and every byte the server sent after it
    // (must be none) until it closed the connection.
    std::pair<http::response<http::empty_body>, std::string> head(const std::string& target) {
        net::io_context cioc;
        beast::tcp_stream stream(cioc);
        stream.connect(tcp::endpoint{net::ip::make_address("127.0.0.1"), acceptor.local_endpoint().port()});
        http::request<http::empty_body> req{http::verb::head, target, 11};
        req.set(http::field::host, "127.0.0.1");
        req.keep_alive(false);
        http::write(stream, req);
        beast::flat_buffer buffer;
        http::response_parser<http::empty_body> parser;
        parser.skip(true);  // a HEAD response has no body, whatever Content-Length says
        http::read_header(stream, buffer, parser);
        std::string rest(static_cast<const char*>(buffer.data().data()), buffer.size());
        boost::system::error_code ec;
        char chunk[512];
        for (;;) {
            const auto n = stream.socket().read_some(net::buffer(chunk), ec);
            if (ec) break;
            rest.append(chunk, n);
        }
        return {parser.release(), rest};
    }
};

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

// Calls a route handler directly, as the transport would for `path` under "/*".
HttpResponse call(const HttpRouteHandler& handler, std::string_view path,
                  http::verb verb = http::verb::get, std::vector<std::pair<std::string, std::string>> headers = {}) {
    http::request<http::string_body> req{verb, std::string(path), 11};
    for (const auto& [k, v] : headers) req.set(k, v);
    return run(handler(HttpRouteRequest{.req = req, .peer = {}, .tls = false, .path = path,
                                        .subpath = path.substr(1)}));
}

std::string header(const HttpResponse& res, http::field f) {
    auto it = res.find(f);
    return it == res.end() ? std::string("<none>") : std::string(it->value());
}

std::string generic(const std::optional<fs::path>& p) {
    if (!p) return "<rejected>";
    const auto u8 = p->generic_u8string();
    return std::string(u8.begin(), u8.end());
}

} // namespace

TEST_CASE("StaticFiles: the path guard refuses traversal, dotfiles, NUL, backslashes, absolute paths") {
    using asio_full_mcp::static_relative_path;
    REQUIRE_EQ(generic(static_relative_path("css/site.css")), std::string("css/site.css"));
    REQUIRE_EQ(generic(static_relative_path("a%20b.txt")), std::string("a b.txt"));
    REQUIRE_EQ(generic(static_relative_path("a+b.txt")), std::string("a+b.txt"));  // "+" is not a space in paths
    REQUIRE_EQ(generic(static_relative_path("a//b/")), std::string("a/b"));
    REQUIRE_EQ(generic(static_relative_path("")), std::string(""));
    REQUIRE_EQ(generic(static_relative_path("caf%C3%A9.txt")), std::string("caf\xC3\xA9.txt"));

    for (const char* bad : {"../secret.txt", "a/../../secret.txt", "%2e%2e/secret.txt", "%2E%2E%2Fsecret.txt",
                            "..%2fsecret.txt", "a/..", "./index.html", "..%5csecret.txt", "a%5c..%5csecret.txt",
                            "a\\b", "index.html%00.png", "a%0ab", "%2Fetc%2Fpasswd", "/etc/passwd",
                            "C:%5cWindows", "c:/x", "C%3a/x", "file.txt:stream", ".env", ".git/config",
                            "a/.hidden/b", "%2egit/config", "%zz", "a%2", "%%32%65%%32%65/secret.txt"}) {
        if (static_relative_path(bad)) {
            throw asio_full_mcp::testing::AssertionFailure{std::string("not rejected: ") + bad};
        }
    }
}

TEST_CASE("StaticFiles: content types by extension") {
    using asio_full_mcp::static_content_type;
    REQUIRE_EQ(static_content_type("index.html"), std::string_view("text/html; charset=utf-8"));
    REQUIRE_EQ(static_content_type("a/b/site.CSS"), std::string_view("text/css; charset=utf-8"));
    REQUIRE_EQ(static_content_type("app.js"), std::string_view("text/javascript; charset=utf-8"));
    REQUIRE_EQ(static_content_type("mod.mjs"), std::string_view("text/javascript; charset=utf-8"));
    REQUIRE_EQ(static_content_type("x.json"), std::string_view("application/json"));
    REQUIRE_EQ(static_content_type("app.js.map"), std::string_view("application/json"));
    REQUIRE_EQ(static_content_type("i.svg"), std::string_view("image/svg+xml"));
    REQUIRE_EQ(static_content_type("i.png"), std::string_view("image/png"));
    REQUIRE_EQ(static_content_type("i.JPG"), std::string_view("image/jpeg"));
    REQUIRE_EQ(static_content_type("i.jpeg"), std::string_view("image/jpeg"));
    REQUIRE_EQ(static_content_type("i.gif"), std::string_view("image/gif"));
    REQUIRE_EQ(static_content_type("i.webp"), std::string_view("image/webp"));
    REQUIRE_EQ(static_content_type("favicon.ico"), std::string_view("image/x-icon"));
    REQUIRE_EQ(static_content_type("r.txt"), std::string_view("text/plain; charset=utf-8"));
    REQUIRE_EQ(static_content_type("f.xml"), std::string_view("application/xml"));
    REQUIRE_EQ(static_content_type("m.wasm"), std::string_view("application/wasm"));
    REQUIRE_EQ(static_content_type("f.woff"), std::string_view("font/woff"));
    REQUIRE_EQ(static_content_type("f.woff2"), std::string_view("font/woff2"));
    REQUIRE_EQ(static_content_type("d.pdf"), std::string_view("application/pdf"));
    REQUIRE_EQ(static_content_type("noext"), std::string_view("application/octet-stream"));
    REQUIRE_EQ(static_content_type("archive.tar.gz"), std::string_view("application/octet-stream"));
    REQUIRE_EQ(static_content_type("dir.html/noext"), std::string_view("application/octet-stream"));
}

TEST_CASE("StaticFiles: register_static_dir and MCP_STATIC_DIR/MCP_STATIC_PREFIX validation") {
    StaticTree tree;
    HttpRouteRegistry routes;
    for (const char* bad_path : {"/assets", "/assets/", "/a*"}) {
        bool threw = false;
        try { asio_full_mcp::register_static_dir(routes, bad_path, tree.www); } catch (const std::invalid_argument&) { threw = true; }
        REQUIRE(threw);
    }
    bool threw = false;
    try { asio_full_mcp::register_static_dir(routes, "/x/*", tree.www / "missing"); } catch (const std::invalid_argument&) { threw = true; }
    REQUIRE(threw);
    threw = false;
    try { asio_full_mcp::register_static_dir(routes, "/x/*", tree.www / "index.html"); } catch (const std::invalid_argument&) { threw = true; }
    REQUIRE(threw);

    using asio_full_mcp::testing::set_env;
    using asio_full_mcp::testing::unset_env;
    unset_env("MCP_STATIC_DIR");
    unset_env("MCP_STATIC_PREFIX");
    REQUIRE_FALSE(asio_full_mcp::static_dir_config_from_env().has_value());
    set_env("MCP_STATIC_DIR", "www");
    REQUIRE_EQ(asio_full_mcp::static_dir_config_from_env()->route_path, std::string("/*"));
    set_env("MCP_STATIC_PREFIX", "/assets/");
    REQUIRE_EQ(asio_full_mcp::static_dir_config_from_env()->route_path, std::string("/assets/*"));
    set_env("MCP_STATIC_PREFIX", "/assets");
    REQUIRE_EQ(asio_full_mcp::static_dir_config_from_env()->route_path, std::string("/assets/*"));
    set_env("MCP_STATIC_PREFIX", "assets");
    threw = false;
    try { (void)asio_full_mcp::static_dir_config_from_env(); } catch (const std::invalid_argument&) { threw = true; }
    REQUIRE(threw);
    unset_env("MCP_STATIC_DIR");
    unset_env("MCP_STATIC_PREFIX");

    REQUIRE_EQ(asio_full_mcp::static_file_options_from_env().cache_control, std::string("no-cache"));
    set_env("MCP_STATIC_MAX_AGE", "3600");
    set_env("MCP_STATIC_CACHE_BYTES", "0");
    set_env("MCP_STATIC_MAX_FILE_BYTES", "1000");
    const auto opts = asio_full_mcp::static_file_options_from_env();
    REQUIRE_EQ(opts.cache_control, std::string("public, max-age=3600"));
    REQUIRE_EQ(opts.cache_bytes, std::uintmax_t{0});
    REQUIRE_EQ(opts.max_file_bytes, std::uintmax_t{1000});
    unset_env("MCP_STATIC_MAX_AGE");
    unset_env("MCP_STATIC_CACHE_BYTES");
    unset_env("MCP_STATIC_MAX_FILE_BYTES");
}

TEST_CASE("StaticFiles: ETag, Last-Modified, 304 on If-None-Match / If-Modified-Since") {
    StaticTree tree;
    const auto handler = asio_full_mcp::static_files_route(tree.www);
    auto res = call(handler, "/site.css");
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(res.body(), std::string("body{color:red}"));
    const std::string etag = header(res, http::field::etag);
    const std::string last_modified = header(res, http::field::last_modified);
    REQUIRE(etag.starts_with("W/\"15-"));  // weak: size + modification time
    REQUIRE(last_modified.ends_with(" GMT"));
    REQUIRE_EQ(header(res, http::field::cache_control), std::string("no-cache"));

    auto again = call(handler, "/site.css", http::verb::get, {{"If-None-Match", etag}});
    REQUIRE_EQ(again.result(), http::status::not_modified);
    REQUIRE(again.body().empty());
    REQUIRE_EQ(header(again, http::field::etag), etag);
    REQUIRE_EQ(header(again, http::field::cache_control), std::string("no-cache"));
    // Weak comparison, lists and "*".
    REQUIRE_EQ(call(handler, "/site.css", http::verb::get, {{"If-None-Match", etag.substr(2)}}).result(),
               http::status::not_modified);
    REQUIRE_EQ(call(handler, "/site.css", http::verb::get, {{"If-None-Match", "\"x\", " + etag}}).result(),
               http::status::not_modified);
    REQUIRE_EQ(call(handler, "/site.css", http::verb::get, {{"If-None-Match", "*"}}).result(),
               http::status::not_modified);
    REQUIRE_EQ(call(handler, "/site.css", http::verb::get, {{"If-None-Match", "W/\"1-2\""}}).result(), http::status::ok);
    // If-Modified-Since: only an exact Last-Modified echo, and ignored next to If-None-Match.
    REQUIRE_EQ(call(handler, "/site.css", http::verb::get, {{"If-Modified-Since", last_modified}}).result(),
               http::status::not_modified);
    REQUIRE_EQ(call(handler, "/site.css", http::verb::get,
                    {{"If-Modified-Since", last_modified}, {"If-None-Match", "\"other\""}}).result(),
               http::status::ok);

    // The file changed: new ETag, the old one no longer matches.
    write_file(tree.www / "site.css", "body{color:blue}");
    auto changed = call(handler, "/site.css", http::verb::get, {{"If-None-Match", etag}});
    REQUIRE_EQ(changed.result(), http::status::ok);
    REQUIRE_EQ(changed.body(), std::string("body{color:blue}"));
    REQUIRE(header(changed, http::field::etag) != etag);

    asio_full_mcp::StaticFileOptions options;
    options.cache_control = "public, max-age=60";
    REQUIRE_EQ(header(call(asio_full_mcp::static_files_route(tree.www, options), "/site.css"), http::field::cache_control),
               std::string("public, max-age=60"));
}

TEST_CASE("StaticFiles: the cache serves a changed file fresh (size or modification time)") {
    StaticTree tree;
    const auto handler = asio_full_mcp::static_files_route(tree.www);  // cache on (default)
    const fs::path file = tree.www / "data.json";
    REQUIRE_EQ(call(handler, "/data.json").body(), std::string("{}"));
    REQUIRE_EQ(call(handler, "/data.json").body(), std::string("{}"));  // from the cache

    write_file(file, "{\"a\":1}");  // other size
    REQUIRE_EQ(call(handler, "/data.json").body(), std::string("{\"a\":1}"));

    // Same size, explicitly different modification time.
    const auto before = fs::last_write_time(file);
    write_file(file, "{\"a\":2}");
    fs::last_write_time(file, before + std::chrono::seconds(10));
    REQUIRE_EQ(call(handler, "/data.json").body(), std::string("{\"a\":2}"));

    // A tiny cache: entries are evicted, every file is still served right.
    asio_full_mcp::StaticFileOptions small;
    small.cache_bytes = 20;
    const auto tiny = asio_full_mcp::static_files_route(tree.www, small);
    for (int i = 0; i < 3; ++i) {
        REQUIRE_EQ(call(tiny, "/site.css").body(), std::string("body{color:red}"));
        REQUIRE_EQ(call(tiny, "/app.js").body(), std::string("console.log(1)"));
        REQUIRE_EQ(call(tiny, "/data.json").body(), std::string("{\"a\":2}"));
    }
}

TEST_CASE("StaticFiles: files above max_file_bytes are refused, above the cache limit read each time") {
    StaticTree tree;
    write_file(tree.www / "big.bin", std::string(4096, 'b'));
    asio_full_mcp::StaticFileOptions options;
    options.max_file_bytes = 4095;
    REQUIRE_EQ(call(asio_full_mcp::static_files_route(tree.www, options), "/big.bin").result(), http::status::not_found);

    options.max_file_bytes = 4096;
    options.cache_max_file_bytes = 100;  // served, not cached
    const auto handler = asio_full_mcp::static_files_route(tree.www, options);
    REQUIRE_EQ(call(handler, "/big.bin").body().size(), std::size_t{4096});
    write_file(tree.www / "big.bin", std::string(4000, 'c'));
    const auto res = call(handler, "/big.bin");
    REQUIRE_EQ(res.body(), std::string(4000, 'c'));
    REQUIRE_EQ(header(res, http::field::content_type), std::string("application/octet-stream"));
}

TEST_CASE("Integration/StaticFiles: folder served at /*: index, types, 404s, traversal refused") {
    StaticTree tree;
    auto state = asio_full_mcp::testing::make_server();
    asio_full_mcp::register_static_dir(state->http_routes, "/*", tree.www);
#ifndef _WIN32
    fs::create_symlink(tree.base / "secret.txt", tree.www / "link_out");
    fs::create_directory_symlink(tree.base, tree.www / "dir_out");
    fs::create_symlink(tree.www / "site.css", tree.www / "link_in");
    fs::create_symlink(tree.www / ".env", tree.www / "link_dotenv");
#endif
    StaticTestServer server(state);

    auto index = server.request(http::verb::get, "/");
    REQUIRE_EQ(index.result(), http::status::ok);
    REQUIRE_EQ(index.body(), std::string("<!doctype html><title>Home</title>"));
    REQUIRE_EQ(header(index, http::field::content_type), std::string("text/html; charset=utf-8"));
    REQUIRE_EQ(header(index, http::field::server), std::string(kServerName));
    REQUIRE_EQ(std::string(index["X-Content-Type-Options"]), std::string("nosniff"));
    REQUIRE(index.find(http::field::accept_ranges) == index.end());
    REQUIRE_EQ(server.request(http::verb::get, "/index.html?v=2").body(), index.body());

    REQUIRE_EQ(header(server.request(http::verb::get, "/site.css"), http::field::content_type),
               std::string("text/css; charset=utf-8"));
    REQUIRE_EQ(header(server.request(http::verb::get, "/app.js"), http::field::content_type),
               std::string("text/javascript; charset=utf-8"));
    REQUIRE_EQ(header(server.request(http::verb::get, "/logo.png"), http::field::content_type), std::string("image/png"));
    REQUIRE_EQ(header(server.request(http::verb::get, "/noext"), http::field::content_type),
               std::string("application/octet-stream"));

    // A directory: redirect to its "/" form, then its index.html; no listing.
    auto dir = server.request(http::verb::get, "/docs?x=1");
    REQUIRE_EQ(dir.result(), http::status::moved_permanently);
    REQUIRE_EQ(header(dir, http::field::location), std::string("/docs/?x=1"));
    REQUIRE_EQ(server.request(http::verb::get, "/docs/").body(), std::string("<p>docs</p>"));
    REQUIRE_EQ(server.request(http::verb::get, "/empty/").result(), http::status::not_found);

    // A missing file gets the built-in 404 page listing the endpoints.
    auto missing = server.request(http::verb::get, "/nope.html");
    REQUIRE_EQ(missing.result(), http::status::not_found);
    REQUIRE(missing.body().find("Endpoint not found") != std::string::npos);

    for (const char* bad : {"/../secret.txt", "/%2e%2e/secret.txt", "/..%2fsecret.txt", "/%2e%2e%2fsecret.txt",
                            "/docs/..%2f..%2fsecret.txt", "/..%5csecret.txt", "/index.html%00", "/%2F..%2Fsecret.txt",
                            "//etc/passwd", "/%252e%252e/secret.txt", "/.env", "/.git/config", "/%2eenv", "/.git/", "/link_out", "/dir_out/secret.txt",
                            "/link_dotenv"}) {
        auto res = server.request(http::verb::get, bad);
        if (res.result() != http::status::not_found || res.body().find("SECRET") != std::string::npos) {
            throw asio_full_mcp::testing::AssertionFailure{std::string("served: ") + bad};
        }
    }
#ifndef _WIN32
    REQUIRE_EQ(server.request(http::verb::get, "/link_in").body(), std::string("body{color:red}"));
#endif

    // GET and HEAD only.
    auto post = server.request(http::verb::post, "/index.html", {}, "{}");
    REQUIRE_EQ(post.result(), http::status::method_not_allowed);
    REQUIRE_EQ(header(post, http::field::allow), std::string("GET, HEAD"));
    REQUIRE_EQ(server.request(http::verb::delete_, "/index.html").result(), http::status::method_not_allowed);

    // 304 through the listener.
    const std::string etag = header(server.request(http::verb::get, "/site.css"), http::field::etag);
    auto cached = server.request(http::verb::get, "/site.css", {{"If-None-Match", etag}});
    REQUIRE_EQ(cached.result(), http::status::not_modified);
    REQUIRE(cached.body().empty());
}

TEST_CASE("Integration/StaticFiles: HEAD sends the GET headers and no body") {
    StaticTree tree;
    auto state = asio_full_mcp::testing::make_server();
    asio_full_mcp::register_static_dir(state->http_routes, "/*", tree.www);
    state->http_routes.register_route({.path = "/fixed.txt", .handler = static_content_route("text/plain", "fixed!")});
    StaticTestServer server(state);

    auto [res, rest] = server.head("/site.css");
    REQUIRE_EQ(res.result(), http::status::ok);
    REQUIRE_EQ(std::string(res[http::field::content_length]), std::string("15"));
    REQUIRE_EQ(std::string(res[http::field::content_type]), std::string("text/css; charset=utf-8"));
    REQUIRE(!std::string(res[http::field::etag]).empty());
    REQUIRE(rest.empty());

    // Other routes too: the transport drops the body of a HEAD response.
    auto [fixed, fixed_rest] = server.head("/fixed.txt");
    REQUIRE_EQ(std::string(fixed[http::field::content_length]), std::string("6"));
    REQUIRE(fixed_rest.empty());
    auto [missing, missing_rest] = server.head("/missing.txt");
    REQUIRE_EQ(missing.result(), http::status::not_found);
    REQUIRE(missing_rest.empty());
}

TEST_CASE("Integration/StaticFiles: exact routes, longer prefixes, /mcp and OAuth endpoints win over a folder") {
    StaticTree tree;
    write_file(tree.base / "assets" / "a.txt", "asset-a");
    write_file(tree.www / "status", "FROM-FOLDER");
    write_file(tree.www / "mcp", "FROM-FOLDER");
    auto state = asio_full_mcp::testing::make_server();  // includes the demo /echo/* route
    asio_full_mcp::register_static_dir(state->http_routes, "/*", tree.www);
    asio_full_mcp::register_static_dir(state->http_routes, "/assets/*", tree.base / "assets");
    state->http_routes.register_route({.path = "/status", .handler = static_content_route("text/plain", "route")});
    StaticTestServer server(state);

    REQUIRE_EQ(server.request(http::verb::get, "/status").body(), std::string("route"));
    REQUIRE_EQ(server.request(http::verb::get, "/assets/a.txt").body(), std::string("asset-a"));
    REQUIRE_EQ(server.request(http::verb::get, "/assets/site.css").result(), http::status::not_found);
    REQUIRE(server.request(http::verb::get, "/echo/x").body().find("Subpath") != std::string::npos);
    REQUIRE_EQ(server.request(http::verb::get, "/site.css").body(), std::string("body{color:red}"));

    auto init = server.request(http::verb::post, "/mcp", {},
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}})");
    REQUIRE_EQ(init.result(), http::status::ok);
    REQUIRE(init.body().find("FROM-FOLDER") == std::string::npos);
    REQUIRE(init.body().find("serverInfo") != std::string::npos);

    // OAuth metadata (exact core routes) still answer with the folder mounted.
    auto auth_state = asio_full_mcp::testing::make_server();
    enable_mcp_auth(*auth_state, McpAuthConfig{
        /* validate_token */ [](std::string_view) { return false; },
        /* authorization_server */ "",
        /* scopes_supported */ {"s"},
        /* resource_name */ "Test",
    });
    asio_full_mcp::register_static_dir(auth_state->http_routes, "/*", tree.www);
    StaticTestServer auth_server(auth_state);
    auto meta = auth_server.request(http::verb::get, "/.well-known/oauth-protected-resource");
    REQUIRE_EQ(meta.result(), http::status::ok);
    REQUIRE(meta.body().find("resource") != std::string::npos);
    REQUIRE_EQ(auth_server.request(http::verb::post, "/mcp", {}, "{}").result(), http::status::unauthorized);
    REQUIRE_EQ(auth_server.request(http::verb::get, "/").body(), std::string("<!doctype html><title>Home</title>"));
}

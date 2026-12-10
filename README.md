# asio-full-mcp: an extendable MCP server library in C++20

[![CI](https://github.com/nettomation/asio-full-mcp/actions/workflows/ci.yml/badge.svg)](https://github.com/nettomation/asio-full-mcp/actions/workflows/ci.yml)
[![macOS + Windows](https://github.com/nettomation/asio-full-mcp/actions/workflows/portability.yml/badge.svg)](https://github.com/nettomation/asio-full-mcp/actions/workflows/portability.yml)
[![Release](https://img.shields.io/github/v/release/nettomation/asio-full-mcp)](https://github.com/nettomation/asio-full-mcp/releases)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
[![MCP 2025-11-25 + 2026-07-28](https://img.shields.io/badge/MCP-2025--11--25%20%7C%202026--07--28-purple)](https://modelcontextprotocol.io/specification)

A general-purpose, fully asynchronous C++20 implementation of a
[Model Context Protocol (MCP)](https://modelcontextprotocol.io) server, built
on Boost.Asio coroutines (`net::awaitable`) and Boost.Beast.

- **Three transports:** stdio, Streamable HTTP (HTTP or HTTPS, with
  Server-Sent Events) and WebSocket (`ws://` / `wss://`).
- **Plugins** add tools, resources, prompts and plain HTTP pages without
  touching the core.
- **OAuth 2.1 sign-in** for plugins (authorization server in the core), so
  users can add a server to Claude, ChatGPT and other MCP apps.
- **Demo plugins** show each extension point
  (`examples/example_server/plugins/`, built into `mcp_example_server`).
- **Installable CMake package** (`asio_full_mcp::core`) with a test target
  (`asio_full_mcp::testing`) for testing your own plugins.

---

## Contents

1. [Quick start](#quick-start)
2. [Use as a library](#use-as-a-library)
3. [Repository layout](#repository-layout)
4. [How a request flows (where to start reading)](#how-a-request-flows-where-to-start-reading)
5. [Module reference](#module-reference)
6. [Building](#building)
7. [Running](#running)
8. [Configuration (environment variables)](#configuration-environment-variables)
9. [Security: DNS-rebinding protection](#security-dns-rebinding-protection)
10. [Protocol notes](#protocol-notes)
11. [Extending: plugins](#extending-plugins)
12. [Authentication: OAuth 2.1](#authentication-oauth-21)
13. [Testing](#testing)
14. [Conformance (official MCP test suite)](#conformance-official-mcp-test-suite)
15. [Known limitations](#known-limitations)

---

## Quick start

```bash
# from the repository root
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)          # first configure downloads Boost (a few minutes)
./build/mcp_server_tests                 # core tests, PASS/FAIL per case
./build/mcp_conformance_tests            # the conformance fixture plugin's tests

# try the demo server over stdio
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26"}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"multiply","arguments":{"a":6,"b":7}}}' \
  | ./build/mcp_example_server --stdio
```

---

## Use as a library

A server is your own `main()` plus plugins; a plugin registers tools,
resources, prompts or pages into the server state. The complete project is
[`examples/standalone/`](examples/standalone/README.md) (CI builds and tests
it); the snippets below are copied from it.

A plugin with one tool (`hello_plugin.cpp`):

<!-- snippet: examples/standalone/hello_plugin.cpp -->
```cpp
#include <asio_full_mcp/plugin_registry.hpp>
#include <asio_full_mcp/server_state.hpp>

namespace {

void register_hello(McpServerState& state) {
    state.tools.register_tool({
        .name = "hello",
        .description = "Returns a greeting for the given name",
        .input_schema = {
            {"type", "object"},
            {"properties", {
                {"name", {{"type", "string"}, {"description", "Who to greet"}}}
            }},
            {"required", json::array({"name"})}
        },
        .handler = [](const json& args, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("Hello, " + args.value("name", std::string("world")) + "!");
        },
        .annotations = {.title = "Say hello", .read_only = true, .destructive = false, .idempotent = true, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("hello", register_hello);
```

The server's `main()` (`main.cpp`); `--stdio` serves stdio, without it
Streamable HTTP and WebSocket (see [Running](#running)):

<!-- snippet: examples/standalone/main.cpp -->
```cpp
#include <asio_full_mcp/run_server.hpp>
#include <asio_full_mcp/server_identity.hpp>

int main(int argc, char* argv[]) {
    // How the server introduces itself (initialize -> serverInfo).
    asio_full_mcp::set_server_identity({.name = "hello-server", .version = "0.1.0", .title = "Hello example"});

    // Command-line flags (--stdio, --port, --bind, --cert, --key, ...). To
    // configure the server in code instead, fill asio_full_mcp::ServerOptions
    // (e.g. from parse_server_options(argc, argv)) and call run_server(options).
    return asio_full_mcp::run_server(argc, argv);
}
```

`CMakeLists.txt` of your project, with the library either installed
(`cmake --install build --prefix <prefix>`, see [Install](#install); then
configure your project with `-DCMAKE_PREFIX_PATH=<prefix>`) or fetched at a
release tag:

```cmake
find_package(asio-full-mcp 0.1 CONFIG REQUIRED)

# or, without an install step:
# include(FetchContent)
# FetchContent_Declare(asio_full_mcp
#     GIT_REPOSITORY https://github.com/nettomation/asio-full-mcp.git
#     GIT_TAG v0.1.0
#     GIT_SHALLOW TRUE)
# FetchContent_MakeAvailable(asio_full_mcp)

asio_full_mcp_add_plugin(hello_plugin SOURCES hello_plugin.cpp)
asio_full_mcp_add_server(hello_server PLUGINS hello_plugin SOURCES main.cpp)
asio_full_mcp_add_test(hello_tests PLUGINS hello_plugin SOURCES test_hello_plugin.cpp)
```

Plugin tests use `asio_full_mcp::testing` (installed with the package; the
test runner's `main()` comes with it), here `test_hello_plugin.cpp`:

<!-- snippet: examples/standalone/test_hello_plugin.cpp -->
```cpp
TEST_CASE("hello: greets the given name") {
    auto state = asio_full_mcp::testing::make_server();
    json response = asio_full_mcp::testing::dispatch(*state, call_hello({{"name", "MCP"}}));
    REQUIRE(response.contains("result"));
    REQUIRE_EQ(response["result"]["content"][0]["text"].get<std::string>(), std::string("Hello, MCP!"));
}
```

A plugin with its own sign-in reads the signed-in user with
`signed_in_subject(ctx)`; its tests make an access token for any subject
with `asio_full_mcp::testing::make_access_token()` (the last test in
`test_hello_plugin.cpp`, details in [Testing](#testing)).

---

## Repository layout

```
asio-full-mcp/
├── CMakeLists.txt          # targets: mcp_core, mcp_example_plugins, mcp_conformance_plugin (OBJECT libs), asio_full_mcp_core + asio_full_mcp_testing (installed libraries), mcp_example_server, mcp_conformance_server, mcp_server_tests, mcp_conformance_tests
├── cmake/                  # asio-full-mcpConfig.cmake.in (template of the installed CMake package config), AsioFullMcpHelpers.cmake (asio_full_mcp_add_plugin/_add_server/_add_test, installed too)
├── README.md
├── CHANGELOG.md            # release notes (Keep a Changelog)
├── gen_certs.sh            # creates a local CA + server certificate in certs/ (for --cert/--key, see Running)
│
├── include/asio_full_mcp/  # public plugin API: what a plugin includes ("asio_full_mcp/...")
│   ├── run_server.hpp              # run_server(argc, argv), ServerOptions, parse_server_options(), run_server(options)
│   ├── plugin_registry.hpp         # PluginRegistry + REGISTER_MCP_PLUGIN macro
│   ├── server_state.hpp            # McpServerState (everything below) + build_default_server()
│   ├── server_identity.hpp         # ServerIdentity: serverInfo name/version/title/icons, who wins
│   ├── tool_registry.hpp           # ToolRegistry, ToolDefinition, ToolContext (per-call context)
│   ├── resource_registry.hpp       # ResourceRegistry: static resources + {var} URI templates
│   ├── prompt_registry.hpp         # PromptRegistry: prompt templates with arguments
│   ├── completion.hpp              # CompletionHandler, complete_from(): argument suggestions (completion/complete)
│   ├── http_routes.hpp             # HttpRouteRegistry: plain HTTP pages served by plugins
│   ├── http_response.hpp           # response builders + security headers (transport, OAuth, pages)
│   ├── mcp_auth.hpp                # optional OAuth protection of /mcp: 401 challenge + resource metadata
│   ├── host_validation.hpp         # HostValidation: DNS-rebinding protection settings (McpServerState member)
│   ├── oauth_provider.hpp          # sign-in for a plugin: OAuthProvider, enable_oauth_server(), signed_in_subject()
│   ├── html_page.hpp               # page frame for plugin pages: page_head(), page_response(), html_escape()
│   ├── base64.hpp                  # base64url_encode() / base64url_decode()
│   ├── server_stats.hpp            # usage counts (tool calls per tool, plugin sections), no personal data
│   ├── https_client.hpp            # outbound HTTPS: verified TLS, https_proxy, deadlines (used by plugins)
│   ├── request_context.hpp         # RequestContext: who is asking (revision, client capabilities/info, log level)
│   ├── logging.hpp                 # LogLevel (debug ... emergency) for ctx.log()
│   ├── client_requests.hpp         # server-to-client requests (elicitation) waiting for the answer
│   ├── client_input.hpp            # InputRequest/InputResult: questions to the client (elicit, sample, roots)
│   ├── session_manager.hpp         # MCP sessions: ids, TTL expiry, MCP_MAX_SESSIONS cap
│   ├── notification_hub.hpp        # fan-out of server notifications (list_changed, resource updates), per-subscriber filters
│   ├── shutdown_coordinator.hpp    # tracks open connections for graceful shutdown
│   ├── common.hpp                  # shared includes + aliases (net, http, beast, ssl, tcp, json)
│   ├── env.hpp                     # env_long() / env_flag(): reading settings
│   ├── utc_time.hpp                # utc_tm(): thread-safe UTC calendar time (gmtime_r / gmtime_s)
│   ├── dispatch.hpp                # dispatch_mcp_request(): one JSON-RPC request through the dispatcher (tests, own transports)
│   ├── http_listener.hpp           # listen_loop(): the HTTP transport on an acceptor the caller owns
│   ├── (version.hpp)               # generated from cmake/version.hpp.in: ASIO_FULL_MCP_VERSION, library_version()
│   └── testing/                    # asio_full_mcp::testing (installed): test framework + helpers for plugin tests
│       ├── test_framework.hpp          # TEST_CASE, REQUIRE, REQUIRE_EQ, the self-registering test registry
│       ├── test_helpers.hpp            # asio_full_mcp::testing::make_server(), asio_full_mcp::testing::dispatch()
│       ├── oauth_test_helpers.hpp      # asio_full_mcp::testing::oauth: LoopbackServer (server on 127.0.0.1 + HTTP client), fake OAuth sign-in, TestKey
│       ├── access_tokens.hpp           # make_access_token(), access_token_subject(): sealed access tokens for any subject
│       └── test_env.hpp                # asio_full_mcp::testing::set_env()/unset_env(): environment variables on every platform
│
├── src/                    # core implementation (internal)
│   ├── run_server.cpp              # CLI flags -> ServerOptions, io_context + worker threads, signal handling
│   ├── server_state.cpp            # build_default_server(): runs the registered plugins; server identity
│   ├── mcp_auth.cpp                # /mcp bearer-token check + resource metadata
│   ├── host_validation.hpp/.cpp    # Host/Origin checks (DNS rebinding), MCP_ALLOWED_HOSTS, rejection log
│   ├── dispatcher.hpp/.cpp         # JSON-RPC method routing (initialize, tools/call, ...)
│   ├── protocol_version.hpp        # supported MCP revisions + version negotiation
│   ├── request_context_parse.hpp   # RequestContext from _meta (2026-07-28) or the session; _meta key names
│   ├── schema_validation.hpp       # checks tool arguments against inputSchema before each handler
│   ├── input_required.hpp          # 2026-07-28 questions: InputRequiredResult, sealed requestState
│   ├── rpc_session.hpp/.cpp        # message helpers shared by the WebSocket and stdio transports
│   ├── stats_routes.hpp            # local-only /stats and /stats.json pages, hourly "stats {...}" log line
│   ├── rate_limiter.hpp            # sliding-window RateLimiter (new sessions, login attempts)
│   ├── trusted_proxy.hpp           # client IP / scheme / host behind a local proxy (MCP_TRUST_PROXY)
│   │
│   ├── transport/                  # Streamable HTTP, WebSocket, stdio + HTTP helpers
│   │   ├── http_transport.hpp/.cpp     # HTTP/HTTPS router: run_http_protocol_loop(), plugin pages, WebSocket upgrade
│   │   ├── http_mcp_endpoint.hpp/.cpp  # POST/GET/DELETE /mcp handlers (sessionless 2026-07-28 + sessions), admission limits
│   │   ├── http_request_metadata.hpp   # 2026-07-28 request headers (MCP-Protocol-Version, Mcp-Method, Mcp-Name) vs body
│   │   ├── http_sse.hpp/.cpp           # chunked SSE framing, ToolCallReply (JSON or event stream per tool call)
│   │   ├── http_listener.cpp           # accept loop, plain/TLS connections, TLS context
│   │   ├── http_response.cpp           # implementation of include/asio_full_mcp/http_response.hpp
│   │   ├── http_stream.hpp             # connection-stream helpers shared by the HTTP files
│   │   ├── ws_transport.hpp/.cpp       # WebSocket session loop (after the upgrade)
│   │   └── stdio_transport.hpp/.cpp    # newline-delimited JSON over stdin/stdout
│   │
│   └── oauth/                      # OAuth 2.1 authorization server, for any plugin (API: oauth_provider.hpp)
│       ├── server.cpp                  # enable_oauth_server(), signed_in_subject(), subject_from_access_token()
│       ├── server.hpp                  # the HTTP endpoints (/.well-known/..., /register, /authorize, /token)
│       ├── protocol.hpp                # rules: registration, /authorize checks, codes, code + refresh grants
│       ├── cimd.hpp                    # client ID metadata documents: URL client_ids, SSRF-safe fetch, cache
│       ├── crypto.hpp                  # seal()/open(): AES-256-GCM under MCP_OAUTH_TOKEN_KEY (stateless tokens)
│       └── pages.hpp                   # sign-in page renderer, form_field(), sign-in rate limits
│
├── examples/
│   ├── example_server/     # mcp_example_server: its own main + the demo plugins
│   │   ├── main.cpp                # its main(): calls asio_full_mcp::run_server()
│   │   └── plugins/                # reference plugins, one file each (multiply, slow_countdown, greet_me, oauth_demo, server resources, service logs)
│   ├── conformance_server/ # mcp_conformance_server: test fixture for the official MCP conformance suite
│   │   ├── main.cpp                # its main(): sets the identity, calls run_server()
│   │   ├── plugins/                # conformance_plugin.cpp: the suite's tools/resources/prompts (test_simple_text, ...)
│   │   ├── tests/                  # the plugin's tests (mcp_conformance_tests)
│   │   └── expected-failures-*.yml # the suite's known failures per protocol revision (CI baseline)
│   └── standalone/         # out-of-tree template: CMakeLists.txt, main.cpp, hello_plugin.cpp, test_hello_plugin.cpp (find_package or FetchContent)
│
└── tests/
    ├── core/               # core unit + integration tests (mcp_server_tests)
    └── support/            # test_main.cpp (the test runner's main()) and access_tokens.cpp of asio_full_mcp::testing
```

Include paths: `include/` (public API, `#include "asio_full_mcp/..."`) and
`src/` (internal headers, e.g. `"dispatcher.hpp"`, `"transport/..."`,
`"oauth/..."`). Plugins compile with `include/` only, exactly what the
installed package gives them: `src/` is on the include path of the core
(`mcp_core`) and of the core tests, never of a plugin target; the
`asio_full_mcp::testing` headers don't need it either (only its compiled
`tests/support/access_tokens.cpp` uses the internal token code). Every public header (`testing/` included)
compiles on its own (target `asio_full_mcp_header_check`, part of the normal
build, option `ASIO_FULL_MCP_HEADER_CHECK`), so a public header that includes
an internal one breaks the build.

Code convention: headers hold types and small synchronous helpers; `.cpp`
files hold coroutines and transports.

---

## How a request flows (where to start reading)

An HTTP `tools/call`, file by file:

1. The application's **`main.cpp`** (e.g.
   `examples/example_server/main.cpp`) calls `run_server()` in
   **`src/run_server.cpp`**: it parses the flags into `ServerOptions`, calls
   `build_default_server()`, starts `listen_loop()` on N worker threads.
2. **`src/server_state.cpp`**: `build_default_server()` runs every plugin
   registered with `REGISTER_MCP_PLUGIN` (minus `MCP_DISABLED_PLUGINS`); the
   plugins fill the registries.
3. **`src/transport/http_listener.cpp`**: `listen_loop()` accepts the connection and
   runs **`src/transport/http_transport.cpp`**'s `run_http_protocol_loop()` (top of the
   file), which reads each request and hands it to one handler. A
   `POST /mcp` goes to `handle_mcp_post()` in **`http_mcp_endpoint.cpp`**,
   which serves a 2026-07-28 request without a session
   (`handle_stateless_post()`) or checks the session, and calls the dispatcher.
4. **`src/dispatcher.cpp`**: `dispatch_mcp_request()` routes by JSON-RPC method;
   for `tools/call` it finds the tool, validates the arguments
   (**`schema_validation.hpp`**), builds a `ToolContext`
   (**`include/asio_full_mcp/tool_registry.hpp`**) and calls the handler.
5. **The plugin's handler**, e.g.
   `examples/example_server/plugins/multiply_tool_plugin.cpp` (smallest) or
   `examples/example_server/plugins/greet_me_tool_plugin.cpp` (asks the user).

WebSocket connections take the same path up to the upgrade in
`run_http_protocol_loop()`, then continue in `transport/ws_transport.cpp` →
`rpc_session.cpp` (`handle_rpc_text`) → dispatcher. stdio:
`transport/stdio_transport.cpp` → `rpc_session.cpp` → dispatcher.

---

## Module reference

| File | Responsibility |
|---|---|
| `include/asio_full_mcp/run_server.hpp`, `src/run_server.cpp` | The library's entry point, called from each application's own `main()`: `parse_server_options()` (CLI flags -> `ServerOptions`), `run_server(options)` (builds the server state, signal handler for graceful shutdown, starts the stdio loop or the TCP acceptor, runs the `io_context` on N threads) and `run_server(argc, argv)` (both in one). See [Your own main()](#your-own-main-and-serveroptions). |
| `include/asio_full_mcp/server_state.hpp`, `src/server_state.cpp` | `McpServerState` bundles all registries, the session and shutdown managers and runtime flags. `build_default_server()` wires the registries' change callbacks to list_changed notifications and applies the enabled plugins (`PluginRegistry::apply_enabled`). |
| `include/asio_full_mcp/tool_registry.hpp` | `ToolDefinition` (name, description, input schema, `streams_progress`, handler, annotations, `required_client_capabilities`), `MissingRequiredClientCapability` + `missing_client_capabilities()`, `ToolRegistry`, and `ToolContext`: request id, shutdown flag, progress reporting, `elicit()`, `sample()`, `list_roots()`, `ask()`, `can_ask()` (questions to the client, `client_input.hpp`), `log()` (log messages to the client), session id, bearer token and `request()` (the `RequestContext`) for the current call. |
| `include/asio_full_mcp/resource_registry.hpp` | Static resources and `{var}` URI templates (e.g. `logs://service/{service_name}`), `ResourceContent` (text or blob). |
| `include/asio_full_mcp/prompt_registry.hpp` | Named prompt templates with typed arguments; the handler returns role-tagged messages. |
| `include/asio_full_mcp/http_routes.hpp` | `HttpRouteRegistry`: plugins register an `HttpRouteDefinition` (path such as `/`, handler that returns a complete HTTP response, `listed`) with `register_route()`. Also `safe_host()` for building URLs from the client-controlled Host header, `static_content_route()` and `endpoint_not_found()` (the 404 listing the paths). |
| `include/asio_full_mcp/http_response.hpp`, `src/transport/http_response.cpp` | Every HTTP response starts here: `text_response()`, `json_response()` (with a `Caching` policy), `method_not_allowed()` (405 + `Allow`), `redirect()`, `set_security_headers()` (no caching, framing, sniffing or Referer; CSP). Sets the `Server` header; used by the transport, the OAuth server, `/stats` and plugin pages. |
| `include/asio_full_mcp/mcp_auth.hpp`, `src/mcp_auth.cpp` | Optional bearer-token protection of `/mcp` (OAuth 2.0 resource server). Off until a plugin calls `enable_mcp_auth()` (directly, or through `enable_oauth_server()`); then requests without a valid token get `401` + `WWW-Authenticate`, and the RFC 9728 metadata is served. See [Protecting /mcp with OAuth](#protecting-mcp-with-oauth). |
| `include/asio_full_mcp/oauth_provider.hpp`, `src/oauth/server.cpp` | Sign-in for a plugin (the API of the core OAuth 2.1 authorization server): `OAuthProvider` (scope, form fields `SignInField`, `verify()`, page texts `SignInTexts`, optional `DemoSignIn`), `enable_oauth_server()` (adds `/.well-known/oauth-authorization-server`, `/register`, `/authorize`, `/token` and calls `enable_mcp_auth()`), `signed_in_subject(ctx)` for tool handlers, `subject_from_access_token()`, `now_seconds()`. See [Adding sign-in (OAuth) to a plugin](#adding-sign-in-oauth-to-a-plugin). |
| `include/asio_full_mcp/html_page.hpp` | `page_head()`/`page_response()` (HTML page with the shared style and the security headers of `http_response.hpp`) and `html_escape()`: the frame of the sign-in page and of plugin pages. |
| `include/asio_full_mcp/base64.hpp` | `base64url_encode()`/`base64url_decode()` (tokens; plugins e.g. for `data:` URIs). |
| `src/oauth/server.hpp` | The authorization server's HTTP endpoints (metadata, registration, `/authorize` incl. the demo button and rate limits, `/token`). |
| `src/oauth/protocol.hpp` | Protocol rules without HTTP: redirect URIs, dynamic client registration (RFC 7591), authorization request checks, PKCE S256, one-time codes (`CodeReplayGuard`), code and refresh grants. Codes and tokens carry the provider's subject (claim `s`). |
| `src/oauth/cimd.hpp` | Client ID Metadata Documents: an https URL as `client_id`, fetched SSRF-safe (public addresses only, no redirects, 8 KB, 5 s), cached. |
| `src/oauth/crypto.hpp` | `seal()`/`open()`: AES-256-GCM under `MCP_OAUTH_TOKEN_KEY`, base64url; `seal_with()`/`open_with()` for another key. |
| `src/oauth/pages.hpp` | `render_sign_in_page()` from the provider's `SignInField`s and `SignInTexts`, `form_field()`, the sign-in rate limits. |
| `include/asio_full_mcp/https_client.hpp` | Outbound HTTPS for plugins: `https_exchange()` (verified TLS + SNI, `https_proxy`, per-step deadline), `client_tls_context()`, `describe()`. |
| `include/asio_full_mcp/plugin_registry.hpp` | `PluginRegistry` singleton and `REGISTER_MCP_PLUGIN("name", fn)`, which registers a plugin function under that name from a static initializer before `main()`; `asio_full_mcp::add_plugin(name, fn)` registers one explicitly (call before `run_server()`). |
| `include/asio_full_mcp/session_manager.hpp` | Random 128-bit session ids (OpenSSL `RAND_bytes`), per-session metadata, inactivity TTL (30 min), termination, `MCP_MAX_SESSIONS` cap. Used by all transports. |
| `include/asio_full_mcp/notification_hub.hpp` | Each connection subscribes a channel with a `NotificationFilter`; `publish()` delivers a notification to every subscriber that wants it without blocking. `subscribe_listen()` counts 2026-07-28 `subscriptions/listen` streams against their cap. |
| `src/subscriptions.hpp` | 2026-07-28 `subscriptions/listen`: the filter from `params.notifications`, the acknowledgment, the `subscriptionId` tag and the graceful-end response; served by HTTP (`http_mcp_endpoint.cpp`) and stdio/WebSocket (`rpc_session.cpp`). |
| `include/asio_full_mcp/shutdown_coordinator.hpp` | Connections register a cancel callback; on shutdown it sets the flag and later force-closes whatever is still open. |
| `src/protocol_version.hpp` | Supported MCP revisions and `initialize` version negotiation; the `MCP-Protocol-Version` header name; the 2026-07-28 revision and the advertised list. |
| `include/asio_full_mcp/request_context.hpp`, `src/request_context_parse.hpp` | `RequestContext` per request (revision, client capabilities/info, log level), what tools read via `ctx.request()`; built by `parse_request_context()` from `_meta` (2026-07-28; missing `clientCapabilities` -> `-32602`) or the session (legacy); `UnsupportedProtocolVersionError`; the `io.modelcontextprotocol/*` `_meta` key names. |
| `include/asio_full_mcp/logging.hpp` | `LogLevel` (the eight RFC 5424 levels), `parse_log_level()`, `log_level_name()`; see [Logging](#logging-log-messages-to-the-client). |
| `include/asio_full_mcp/dispatch.hpp`, `src/dispatcher.hpp/.cpp` | `dispatch_mcp_request()` (public): transport-independent JSON-RPC routing: `initialize`, `ping`, `logging/setLevel` (the last three not for 2026-07-28: `-32601`), `tools/*`, `resources/*`, `prompts/*`. Never throws (bad input becomes a JSON-RPC error). `check_mcp_request()`: the checks before any handler (request context, required client capabilities -> `-32021`), also used by 2026-07-28 HTTP to answer them with `400`. Also the JSON helpers `make_rpc_error()` and `json_string_or()` used by the transports. |
| `src/schema_validation.hpp` | `validate_tool_arguments()`: `type`, `required`, `properties`, `minimum`, `maximum`, `enum`; run by the dispatcher before every tool handler. |
| `src/input_required.hpp` | 2026-07-28 multi round-trip requests for `ctx.ask()` (and `elicit()`/`sample()`/`list_roots()`) in tools and prompts: the MRTR input callback (keys, capability filter, answers), `requestState` sealing and checks (caller, tool/prompt, arguments, question, expiry), `InputRequiredResult` with every open question. |
| `include/asio_full_mcp/client_requests.hpp` | `PendingClientRequests`: our `elicitation/create` requests waiting for the client's response (matched by id and session). |
| `include/asio_full_mcp/client_input.hpp` | `InputRequest` (elicitation, sampling, roots; caller-chosen key), `InputResult` (= `ElicitResult`), `client_supports_form_elicitation()`, `client_supports_input()`. |
| `src/rpc_session.hpp/.cpp` | The session core of the message-based transports (WebSocket, stdio): `run_message_loop()` (one coroutine per message, notification forwarding after `initialize`, cancel open questions and wait for running calls at end of input), `handle_rpc_text()` (parse, notification vs request, progress, elicitation, sampling and roots, 2026-07-28 `subscriptions/listen` and its `notifications/cancelled`), `make_serialized_sink()` (one write at a time), `SessionScope` (shutdown registration, notification and listen subscriptions and session, torn down in one fixed order), `is_benign_disconnect()`, `session_can_elicit()`, `session_can_request()`, `bearer_token_from()`. HTTP uses the token, progress, elicitation, sampling/roots, `SessionScope` and disconnect helpers (see [Transport differences](#transport-differences)). Sharing this is what keeps WebSocket and stdio behaving the same. |
| `src/transport/http_transport.hpp/.cpp` | Streamable HTTP over plain TCP or TLS (templated over the stream type). The `.cpp` is the router: `run_http_protocol_loop()` (start reading here) reads each request with a deadline and hands it to one handler: bearer-token check, WebSocket upgrade hand-off, plugin pages or 404, `MCP-Protocol-Version` check, the `/mcp` handlers; HTTPS enforcement behind a proxy. The header lists the files below and declares `create_server_ssl_context()`; `listen_loop()` is public (`include/asio_full_mcp/http_listener.hpp`). |
| `src/transport/http_mcp_endpoint.hpp/.cpp` | The `/mcp` handlers: `handle_mcp_post()` (2026-07-28 requests without a session, with a per-request rate limit; otherwise the session lifecycle; dispatch, JSON or SSE answer), `handle_notification_stream()` (`GET`) and the 2026-07-28 `subscriptions/listen` stream (one SSE writer for both), `handle_mcp_delete()`; `admit_new_session()` (per-IP/global `initialize` rate limit, `MCP_MAX_SESSIONS`), also used for WebSocket upgrades. |
| `src/transport/http_sse.hpp/.cpp` | Chunked SSE framing (`format_http_chunk()`, events, keepalive comments, terminator) and `ToolCallReply`, which answers a tool call with plain JSON or starts an event stream on its first progress/elicitation message. |
| `src/transport/http_listener.cpp` | `listen_loop()`, the plain and TLS connection coroutines (TLS handshake deadline, shutdown registration, close) and `create_server_ssl_context()`. |
| `src/transport/http_stream.hpp` | `peer_address()`, `send_response()`, `kIsTlsStream`, `kMcpSessionHeader`: helpers over the connection stream shared by the HTTP files. |
| `src/transport/ws_transport.hpp/.cpp` | Completes the WebSocket handshake and runs `run_message_loop()` with one JSON-RPC message per text frame. |
| `src/transport/stdio_transport.hpp/.cpp` | Non-blocking stdin/stdout running `run_message_loop()` with one message per line: POSIX `stream_descriptor`; on Windows a reader thread with blocking `ReadFile` plus `WriteFile` (pipes there have no overlapped I/O). |
| `include/asio_full_mcp/common.hpp` | Includes for Boost.Asio/Beast, OpenSSL, nlohmann::json, and the aliases used everywhere. |
| `include/asio_full_mcp/env.hpp` | `env_long()` and `env_flag()`: every setting is parsed the same way (invalid = default). |
| `include/asio_full_mcp/utc_time.hpp` | `utc_tm()`: thread-safe UTC calendar time on POSIX (`gmtime_r`) and Windows (`gmtime_s`). |
| `src/rate_limiter.hpp` | Thread-safe sliding-window `RateLimiter` with a global cap and bounded memory. |
| `include/asio_full_mcp/host_validation.hpp`, `src/host_validation.hpp/.cpp` | DNS-rebinding protection: `HostValidation` (on/off + allowed hosts, in `McpServerState`), `check_host_and_origin()` (run first for every HTTP request by `run_http_protocol_loop()`), `host_of_authority()`/`host_of_origin()` parsing, `resolve_host_validation()` (ServerOptions + environment, used by `run_server()`), the bounded rejection log. See [Security](#security-dns-rebinding-protection). |
| `src/trusted_proxy.hpp` | `trust_proxy()`, `client_key()`, `client_used_https()`, `client_host()`: believe proxy headers only with `MCP_TRUST_PROXY=1` and a loopback peer. |
| `include/asio_full_mcp/testing/*`, `tests/support/*.cpp` | `asio_full_mcp::testing`: test framework, test runner `main()` and helpers for plugin tests, see [Testing](#testing). |
| `examples/example_server/main.cpp`, `examples/example_server/plugins/*` | The example server: its own `main()` and the demo plugins, see [Bundled plugins](#bundled-plugins). |

---

## Building

### Requirements

- CMake >= 3.20
- A C++20 compiler with coroutine support (GCC >= 10, Clang >= 14,
  MSVC >= 19.29). Built and tested in CI on Linux (GCC 14), macOS (Apple
  clang) and Windows (MSVC, Ninja); see
  [Continuous integration](#continuous-integration)
- OpenSSL development libraries (`libssl-dev` / `openssl-devel`): session
  ids, TLS, token encryption
- Internet access on the first configure: Boost 1.85 and nlohmann/json are
  fetched with CMake `FetchContent` and cached in the build directory

### Targets

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

| Binary | Contents |
|---|---|
| `build/mcp_example_server` | MCP core + the demo plugins. Skip with `-DMCP_BUILD_EXAMPLES=OFF`. |
| `build/mcp_conformance_server` | MCP core + the conformance fixture plugin, for the [official test suite](#conformance-official-mcp-test-suite); not a server to deploy. Also skipped with `-DMCP_BUILD_EXAMPLES=OFF`. |
| `build/mcp_server_tests` | The core tests (`tests/core/`); linked with the demo plugins, which some core tests use |
| `build/mcp_conformance_tests` | The conformance fixture plugin's tests (`examples/conformance_server/tests/`); links only the core, that plugin and `asio_full_mcp::testing` (public API only, like an application's plugin tests) |

Each server has its own `main.cpp` (`examples/conformance_server/main.cpp`
sets its identity, `examples/example_server/main.cpp` only calls
`run_server()`) and links a different plugin library. The core and the
plugins are CMake `OBJECT` libraries, so the core is
compiled once for all binaries. They must be `OBJECT`, not static,
libraries: a plugin is referenced only by its own static initializer, and a
linker would drop it from a static archive. The plugin libraries and both
servers are made with the helpers `asio_full_mcp_add_plugin()` and
`asio_full_mcp_add_server()`, the conformance tests with
`asio_full_mcp_add_test()` (`cmake/AsioFullMcpHelpers.cmake`, next
section).

The build also makes `asio_full_mcp_core` (alias `asio_full_mcp::core`), a
static library made from the core's object files (nothing is compiled
twice). It is the library that gets installed (next section); the
repository's own binaries don't use it. `asio_full_mcp_testing` (alias
`asio_full_mcp::testing`) is installed with it: see [Testing](#testing).

### Install

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
cmake --install build --prefix "$HOME/.local/asio-full-mcp"
```

This installs the CMake package `asio-full-mcp` (version 0.1.0): the static
core library, the static testing library, the public headers
`include/asio_full_mcp/` (with `testing/`) and `lib/cmake/asio-full-mcp/`
with the exported targets `asio_full_mcp::core` and `asio_full_mcp::testing`
and the CMake helpers below. No binaries are installed and the core has no
`main()`: every server brings its own `main.cpp`. Another project then uses
it like this:

```cmake
find_package(asio-full-mcp 0.1 CONFIG REQUIRED)  # -DCMAKE_PREFIX_PATH=<prefix>
asio_full_mcp_add_plugin(my_plugin SOURCES my_plugin.cpp)
asio_full_mcp_add_server(my_server PLUGINS my_plugin SOURCES main.cpp)
asio_full_mcp_add_test(my_tests PLUGINS my_plugin SOURCES test_my_plugin.cpp)
```

The package exposes only `include/asio_full_mcp/`, which is the whole plugin
API, sign-in included (`oauth_provider.hpp`); every installed header includes
only other installed headers, Boost, nlohmann/json, OpenSSL and the standard
library.

#### Plugins across the package boundary

Plugins register themselves from a static initializer
(`REGISTER_MCP_PLUGIN`). Nothing else references a plugin's object file, so
when the plugin sits in a static library (`add_library(... STATIC)`) the
linker silently leaves it out and the server starts without its tools. Two
ways avoid that:

- CMake helpers (`cmake/AsioFullMcpHelpers.cmake`, included by the package
  config and used by this repository's own `CMakeLists.txt`):
  - `asio_full_mcp_add_plugin(<target> SOURCES <src>... [LINK_LIBRARIES <lib>...])`
    builds the plugin as an `OBJECT` library linked to the core;
  - `asio_full_mcp_add_server(<target> PLUGINS <plugin>... SOURCES <src>... [LINK_LIBRARIES <lib>...])`
    builds an executable from the application's `SOURCES` (required: they
    contain its `main()`), the core and the plugin objects. It stops with an
    error if `SOURCES` is missing or a plugin is not an `OBJECT` library;
  - `asio_full_mcp_add_test(<target> PLUGINS <plugin>... SOURCES <src>... [LINK_LIBRARIES <lib>...])`
    builds a test executable from the test files, the core, the plugin
    objects and `asio_full_mcp::testing` (which brings `main()`), with the
    same plugin check.
- Explicit registration, for plugins that live in a static library or don't
  want static initializers: call `asio_full_mcp::add_plugin(name, fn)`
  (`plugin_registry.hpp`) in your own `main()` before `run_server()`:

  ```cpp
  int main(int argc, char* argv[]) {
      asio_full_mcp::add_plugin("multiply", register_multiply_tool);
      return asio_full_mcp::run_server(argc, argv);
  }
  ```

  Such an executable links the core and the library normally
  (`target_link_libraries(my_server PRIVATE my_static_lib asio_full_mcp::core)`).

Both ways use the same registry: plugins run in registration order (static
initializers first), `MCP_DISABLED_PLUGINS` matches the name exactly, and
names are unique: the first registration of a name wins and later ones are
ignored (`add_plugin()` returns `false`). A plugin can therefore offer both
`REGISTER_MCP_PLUGIN` and an explicit call; whichever runs second is a no-op.

Versions: 0.x releases are compatible only within the same major.minor
(`find_package(asio-full-mcp 0.1)` accepts 0.1.x), as SemVer allows breaking
changes in a 0.x minor release.

Dependencies of the installed package:

- By default Boost and nlohmann/json are downloaded (`FetchContent`), and
  `cmake --install` installs the fetched Boost subset (Asio, Beast, System
  and their dependencies) and nlohmann/json into the same prefix, with their
  own CMake config files. `find_package(asio-full-mcp)` finds them there;
  only OpenSSL comes from the system.
- `-DASIO_FULL_MCP_USE_SYSTEM_DEPS=ON` uses an installed Boost (>= 1.85, CMake
  config) and nlohmann/json (>= 3.11.3) via `find_package` instead; nothing
  is downloaded and they are not installed with the package.
- Either way the package asks for exactly the Boost and nlohmann/json
  versions it was built with: the compiled core inlines their templates, so
  a consumer must compile against the same headers.
- `-DASIO_FULL_MCP_INSTALL=OFF` skips all install rules (the default when the
  project is added with `add_subdirectory()`/`FetchContent`).

As a subproject (`add_subdirectory()`/`FetchContent`) the repository builds
only the libraries (`asio_full_mcp::core`, `asio_full_mcp::testing`) and the
helpers: `ASIO_FULL_MCP_BUILD_APPS` (`mcp_example_server`,
`mcp_conformance_server`), `ASIO_FULL_MCP_BUILD_TESTS`
(`mcp_server_tests`, `mcp_conformance_tests`),
`ASIO_FULL_MCP_HEADER_CHECK` and `ASIO_FULL_MCP_INSTALL` default to ON only
when it is the top-level project.

[`examples/standalone/`](examples/standalone/README.md) is a complete
out-of-tree project (one plugin, one server, the plugin's tests) built either against the
installed package or with `FetchContent`; copy it to start your own server.

### Your own main() and ServerOptions

The library has no `main()`; every application owns one (identity,
configuration, explicit `add_plugin()` calls, ...). The smallest:

```cpp
#include "asio_full_mcp/run_server.hpp"

int main(int argc, char* argv[]) { return asio_full_mcp::run_server(argc, argv); }
```

`run_server(argc, argv)` is `run_server(parse_server_options(argc, argv))`.
To configure the server in code, fill `asio_full_mcp::ServerOptions`
(`run_server.hpp`; one field per [command-line flag](#running), defaults as
without flags) and call `run_server(options)`:

```cpp
int main(int argc, char* argv[]) {
    asio_full_mcp::ServerOptions options = asio_full_mcp::parse_server_options(argc, argv);
    options.port = 9000;               // --port
    options.bind_address = "127.0.0.1"; // --bind
    // options.stdio = true;           // --stdio
    // options.cert_file / key_file    // --cert / --key: TLS
    return asio_full_mcp::run_server(options);
}
```

| Field | Flag | Default |
|---|---|---|
| `stdio` | `--stdio` | `false` |
| `stateless` | `--stateless` | `false` |
| `threads` | `--threads <n>` | number of CPU cores (`0` means the same) |
| `port` | `--port <n>` | `8080` |
| `bind_address` | `--bind <ip>` | `"0.0.0.0"` |
| `cert_file`, `key_file` | `--cert`, `--key` | empty (plain HTTP) |
| `client_ca_file` | `--client-ca` | empty |
| `dns_rebinding_protection` | none (code or `MCP_DNS_REBINDING_PROTECTION`) | unset: the environment decides, on when that is unset too |
| `allowed_hosts` | none (code or `MCP_ALLOWED_HOSTS`) | empty: only `localhost`, `127.0.0.1`, `::1` |

The last two have no command-line flag; see
[Security: DNS-rebinding protection](#security-dns-rebinding-protection).

`run_server(options)` returns 1 with a message when only one of
`cert_file`/`key_file` is set, `bind_address` is not an IP address or TLS
can't be initialised. All other settings stay environment variables
([Configuration](#configuration-environment-variables)).

### Continuous integration

`.github/workflows/ci.yml` runs on every push to `main` and on pull requests
(Linux, GCC): the build with the public header check, warnings check and
tests (`mcp_server_tests` and `mcp_conformance_tests`, RelWithDebInfo);
both test binaries in a Debug build with AddressSanitizer and
UndefinedBehaviorSanitizer; `examples/standalone` built and its plugin tests
run against an installed package (which must contain
`asio_full_mcp::testing` and no plugin code); and `examples/standalone`
with this checkout as its `FetchContent` source. Every
server built is started over stdio and must list its tool. The
`conformance` job runs the official MCP conformance suite against
`mcp_conformance_server` (see [Conformance](#conformance-official-mcp-test-suite)).

`.github/workflows/portability.yml` builds everything and runs the two
test binaries plus a stdio smoke test of the servers on macOS (Apple clang,
Homebrew OpenSSL) and Windows (MSVC + Ninja, the runner's OpenSSL) on every
pull request and push to `main`; a failing platform fails the check. It can
also be started manually for one platform (Actions -> Run workflow, input
`platforms`: `all`/`windows`/`macos`).
MSVC-specific compiler settings (`/bigobj`, `/utf-8`, `NOMINMAX`, ...) are
in `CMakeLists.txt`.

---

## Running

Both servers take the same flags (parsed by `parse_server_options()`, see
[Your own main()](#your-own-main-and-serveroptions)). Settings beyond the
flags are environment variables (see
[Configuration](#configuration-environment-variables)).

```bash
./build/mcp_example_server --stdio                          # stdio
./build/mcp_example_server --port 8080 --bind 127.0.0.1     # http://127.0.0.1:8080/mcp
./build/mcp_example_server --port 8443 --cert server.pem --key server-key.pem   # HTTPS (and wss://)
```

| Flag | Description |
|---|---|
| `--stdio` | Run the stdio transport instead of HTTP. |
| `--port <n>` | TCP port for HTTP/HTTPS (default `8080`). |
| `--bind <ip>` | Listen address (default `0.0.0.0`). Use `127.0.0.1` for local clients only. |
| `--threads <n>` | `io_context` worker threads (default: number of CPU cores). |
| `--stateless` | Disable `Mcp-Session-Id` tracking/enforcement (HTTP). |
| `--cert <path>` | PEM certificate chain; enables TLS. Requires `--key`. |
| `--key <path>` | PEM private key. Requires `--cert`. |
| `--client-ca <path>` | PEM CA bundle; require and verify client certificates (mutual TLS). |

### HTTPS with a local CA (`gen_certs.sh`)

`gen_certs.sh` creates a local CA and a server certificate for this host
in `certs/` (once; `--force` regenerates them):

```bash
./gen_certs.sh
./build/mcp_example_server --port 8443 --cert certs/server.pem --key certs/server-key.pem
```

Clients must trust the generated `certs/ca.pem` (for example a client's
"CA certificate" / `ssl_verify` setting), or use a certificate from a public
CA.

---

## Configuration (environment variables)

Read once at startup. Unset or invalid values mean the default.

**MCP core**

| Variable | Default | Meaning |
|---|---|---|
| `MCP_MAX_SESSIONS` | `1000` | Max live MCP sessions (all transports); when full, new sessions get `503` + `Retry-After`. Also the max of open 2026-07-28 `subscriptions/listen` streams (all transports together). |
| `MCP_STATS` | on | Usage statistics at `/stats` (HTML) and `/stats.json`, answered only to direct requests on the server itself (loopback, no proxy headers); through a tunnel/proxy they are 404. Counts only, no personal data. `0` turns the pages and the log line off. |
| `MCP_STATS_LOG_MINUTES` | `60` | Interval of the `stats {...}` line in the server log (the record that survives restarts); `0` = off. |
| `MCP_INIT_MAX_PER_MINUTE` | `30` | New sessions (`initialize`, WebSocket upgrades) per client IP per minute; `429` beyond. |
| `MCP_STATELESS_MAX_PER_MINUTE` | `600` | Sessionless (2026-07-28) HTTP requests per client IP per minute; `429` beyond. |
| `MCP_STATELESS_GLOBAL_PER_MINUTE` | `6000` | Sessionless (2026-07-28) HTTP requests from all clients per minute. |
| `MCP_INIT_GLOBAL_PER_MINUTE` | `600` | New sessions from all clients per minute. |
| `MCP_READ_TIMEOUT_SECONDS` | `60` | Deadline for receiving each HTTP request; also the keep-alive idle limit. |
| `MCP_SSE_KEEPALIVE_SECONDS` | `25` | Idle interval after which an open event stream (`GET /mcp`, a `subscriptions/listen` stream, a tool call waiting for the user) sends `: keepalive`, so proxies don't drop it (Cloudflare: ~100 s). |
| `MCP_DISABLE_WEBSOCKET` | unset | `1` = refuse WebSocket upgrades (`404`), for deployments whose clients only use Streamable HTTP. |
| `MCP_DISABLED_PLUGINS` | unset | Comma-separated plugin names to skip (see [Bundled plugins](#bundled-plugins) for the names). |
| `MCP_OAUTH_TOKEN_KEY` | required with a sign-in plugin | 64 hex chars (32 bytes) AES-256 key for the OAuth server's client ids, codes and tokens (`oauth/crypto.hpp`). Changing it signs everyone out. |
| `MCP_OAUTH_LOGIN_MAX_ATTEMPTS` | `5` | Sign-in POSTs (`/authorize`) per client per window. |
| `MCP_OAUTH_LOGIN_WINDOW_SECONDS` | `900` | Sign-in rate-limit window. |
| `MCP_OAUTH_LOGIN_GLOBAL_MAX` | `100` | Sign-in POSTs from all clients per window. |
| `MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE` | `30` | "Try the demo" sign-ins from all clients per minute (each creates demo state). The button counts against the per-client sign-in limit but not the global one, so demo visitors can't lock real accounts out. |
| `https_proxy` / `HTTPS_PROXY` | unset | Outbound HTTP CONNECT proxy for plugin calls through `https_client.hpp` (e.g. to a plugin's cloud API). Not used for client metadata documents. |
| `MCP_TRUST_PROXY` | unset | `1` = running behind a local reverse proxy or tunnel: take the client's IP (`CF-Connecting-IP` / `X-Forwarded-For`), scheme (`X-Forwarded-Proto`) and host (`X-Forwarded-Host`) from its headers, only when the TCP peer is loopback. Affects the session rate limit, the HTTPS redirect and the URLs in OAuth metadata and pages. A forwarded host must also be in `MCP_ALLOWED_HOSTS`. |
| `MCP_ALLOWED_HOSTS` | unset | Comma-separated host names / IP addresses accepted in `Host`, `Origin` (and a trusted proxy's `X-Forwarded-Host`) besides `localhost`, `127.0.0.1` and `::1`, e.g. `mcp.example.com`. Ports are ignored. **Required for any deployment reached under another name** (public host name, LAN IP), see [Security](#security-dns-rebinding-protection). |
| `MCP_DNS_REBINDING_PROTECTION` | on | `0` / `false` / `off` = do not check `Host` and `Origin` at all. A value set in `ServerOptions::dns_rebinding_protection` wins over this. |

**Example plugins** (`mcp_example_server`)

| Variable | Default | Meaning |
|---|---|---|
| `MCP_EXAMPLE_OAUTH_PASSWORD` | unset | Turns on the `oauth_demo` plugin: `/mcp` then needs a sign-in with this password (demo only; needs `MCP_OAUTH_TOKEN_KEY`). |
| `MCP_EXAMPLE_OAUTH_USER` | `demo` | User name of the `oauth_demo` sign-in. |

Recommended for a public server behind a tunnel or reverse proxy:

```
MCP_TRUST_PROXY=1
MCP_ALLOWED_HOSTS=<your public host name>
```

---

## Security: DNS-rebinding protection

A web page can make a visitor's browser send requests to a server on the
visitor's own machine or network: the attacker's host name is made to
resolve to `127.0.0.1` (DNS rebinding), or the page simply posts to
`http://localhost:8080/mcp`. The MCP specification therefore requires
servers to validate the `Origin` header, and local servers to bind to
loopback. The HTTP transport checks every request **before anything else**
(routing, OAuth, rate limits, JSON-RPC), on `/mcp`, the OAuth endpoints,
metadata documents, plugin pages and WebSocket upgrades alike. stdio is not
affected.

| Request | Answer |
|---|---|
| no `Host` header (or an empty one, or several) | `400`, `Missing Host header` |
| `Host` names a host that is not allowed | `403`, `Host not allowed` |
| `Origin` present and its host not allowed; also `Origin: null` and unparsable values | `403`, `Origin not allowed` |
| no `Origin` (non-browser clients) | checked by `Host` only |
| behind a trusted proxy (`MCP_TRUST_PROXY=1`, loopback peer): `X-Forwarded-Host` not allowed | `403`, `Host not allowed` |

On `/mcp` the body is a JSON-RPC error (`{"jsonrpc":"2.0","error":{"code":-32000,"message":"Host not allowed"}}`),
on other paths plain text; the connection is closed afterwards.

Allowed are always `localhost`, `127.0.0.1` and `::1`, plus the hosts in
`MCP_ALLOWED_HOSTS` and `ServerOptions::allowed_hosts` (both lists apply).
Only the host part is compared, case-insensitively: the port and IPv6
brackets are ignored (`Host: [::1]:8080` is `::1`). There are no wildcards.

Behind a trusted local proxy both the `Host` header the proxy sends and
the `X-Forwarded-Host` it reports must be allowed: the forwarded host is
the one the client used and the one OAuth metadata URLs are built from, and
a proxy that rewrites `Host` to the upstream address (`127.0.0.1`) would
otherwise let any name through.

Switching it off: `MCP_DNS_REBINDING_PROTECTION=0` (also `false`/`off`),
or `options.dns_rebinding_protection = false` in the application's
`main()`. When the field is set in code it wins over the environment;
when it is unset (the default) the environment decides, and without the
variable protection is on.

```cpp
asio_full_mcp::ServerOptions options = asio_full_mcp::parse_server_options(argc, argv);
options.allowed_hosts = {"mcp.example.com"};   // added to MCP_ALLOWED_HOSTS
// options.dns_rebinding_protection = false;   // only if something else does this job
return asio_full_mcp::run_server(options);
```

At startup the HTTP server logs the result, e.g.
`DNS-rebinding protection: on (allowed hosts: localhost, 127.0.0.1, ::1, mcp.example.com)`,
plus `Warning: listening on 0.0.0.0 but only localhost is allowed; set MCP_ALLOWED_HOSTS`
when it listens on a non-loopback address with no extra host configured
(the default `--bind 0.0.0.0` does). Invalid entries in `MCP_ALLOWED_HOSTS`
are reported and ignored. Each rejected `Host`/`Origin` value is logged
once as a warning (cut to 80 printable characters; at most 100 distinct
values per process, so a flood can't fill the log).

HTML pages send `Referrer-Policy: same-origin` rather than `no-referrer`:
with `no-referrer`, browsers send `Origin: null` on form posts (Fetch
standard), which the check refuses, so the sign-in form would stop
working. `same-origin` still never sends a `Referer` to another site.

**Upgrade note:** deployments reached via a public hostname (or a LAN
address / any name other than localhost) must set `MCP_ALLOWED_HOSTS`
before upgrading to this version; otherwise every request from outside
gets `403 Host not allowed`.

---

## Protocol notes

### Protocol versions (`protocol_version.hpp`)

Supported MCP revisions: `2025-11-25`, `2025-06-18`, `2025-03-26`,
`2024-11-05`. `initialize` answers with the revision the client asked for
if it is one of these, otherwise with the newest. Over HTTP, requests after
`initialize` may carry `MCP-Protocol-Version`; an unsupported value gets
`400` with an `UnsupportedProtocolVersionError` body (below), a missing
header means `2025-03-26`. Newer revisions only add
optional features, so one implementation serves them all.

### Revision 2026-07-28 (`request_context.hpp`, `request_context_parse.hpp`, `http_request_metadata.hpp`), in progress

2026-07-28 drops the `initialize` handshake: every request names its
revision, capabilities and client in `params._meta`
(`io.modelcontextprotocol/protocolVersion`, `.../clientCapabilities`,
`.../clientInfo`, optional `.../logLevel`). The server is dual-era and
decides per request:

- `_meta` names `2026-07-28`: the request is served from its `_meta` alone
  (session capabilities are ignored), and its result gets `"resultType":
  "complete"` and `_meta["io.modelcontextprotocol/serverInfo"]`
  (`state.server_info`); list/read results also get `ttlMs: 0` and
  `cacheScope: "private"`. `clientCapabilities` is required (`{}` = none);
  missing or not an object gets Invalid params (`-32602`; over HTTP `400`).
  `clientInfo` and `logLevel` are optional (`logLevel` must be a level
  name, else `-32602`). `initialize`, `ping` and `logging/setLevel` do not
  exist in this revision: Method not found (`-32601`; over HTTP `404`).
- `_meta` names another revision: `UnsupportedProtocolVersionError`
  (`-32022`, `data: {supported: ["2026-07-28", "2025-11-25"], requested}`).
- no `protocolVersion` in `_meta` (or a legacy revision): exactly the
  session-based behaviour above.

`server/discover` answers `supportedVersions` `["2026-07-28", "2025-11-25"]`,
the capabilities (`tools`, `resources`, `prompts`, `logging`) and `serverInfo`, for
requests of either era. All transports serve 2026-07-28 requests without
`initialize` (HTTP: see below). Asking the user is an `InputRequiredResult`
(multi round-trip requests, see [Asking the user](#asking-the-user-elicitation)).
Log messages follow the request's `logLevel` (see
[Logging](#logging-log-messages-to-the-client)).
Change notifications are opt-in through `subscriptions/listen` (see
[Change notifications](#change-notifications-list_changed-and-resource-updates)).

Plugins read the context of the current request with `ctx.request()`
(a `RequestContext`): `protocol_version`, `modern`, `client_capabilities`,
`client_info`, `log_level` and `session_id`. For legacy requests the fields
come from the session's `initialize` (`log_level` from `logging/setLevel`),
for 2026-07-28 from the request itself, so one check serves both:

```cpp
.handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
    const RequestContext& r = ctx.request();
    std::string client = r.client_info.is_object() ? r.client_info.value("name", "") : "";
    co_return ToolRegistry::make_text_result("Hello " + client + " (" + r.protocol_version + ")");
}
```

### HTTP: both revisions on one endpoint

`POST /mcp` serves both eras; the client chooses per request:

- **2026-07-28** (sessionless): the request carries
  `MCP-Protocol-Version: 2026-07-28` and/or `_meta`
  `io.modelcontextprotocol/protocolVersion: "2026-07-28"`. No `initialize`,
  no `Mcp-Session-Id` (one sent by the client is ignored, none is issued).
  The headers must mirror the body (`http_request_metadata.hpp`):
  `MCP-Protocol-Version` = the `_meta` version, `Mcp-Method` = `method`,
  `Mcp-Name` = `params.name` / `params.uri` for `tools/call`, `prompts/get`,
  `resources/read` (`=?base64?...?=` is decoded); missing or different
  values get `400` with `HeaderMismatch` (`-32020`). A request whose body
  lacks `_meta`, the `_meta` `protocolVersion` or `clientCapabilities` is
  malformed: `400` with Invalid params (`-32602`); a missing
  [required client capability](#required-client-capabilities): `400` with
  `-32021`. Unknown or removed method (`initialize`, `ping`,
  `logging/setLevel`): `404`
  with `-32601`; unsupported version: `400` with `-32022`. Answers are JSON,
  or an SSE stream for tools that report progress when the request carries
  a `_meta.progressToken`, or log when it carries a `_meta` `logLevel`
  (progress and log messages on that request's own stream). Notifications get `202`. `GET` and `DELETE` with
  the 2026-07-28 header get `405` (`Allow: POST`). The bearer token is
  checked on every request as before. Each request passes a per-client
  rate limit (`MCP_STATELESS_MAX_PER_MINUTE`, `MCP_STATELESS_GLOBAL_PER_MINUTE`;
  `429` + `Retry-After`), since there is no session admission to pay once.
- **2025-11-25 and older** (no 2026-07-28 header or `_meta` version):
  exactly the session lifecycle below, including `GET` (notification
  stream) and `DELETE`. Their `_meta` (e.g. only a `progressToken`) is
  not checked for the 2026-07-28 fields.

A dual-era client can simply try 2026-07-28: an error body with a modern
code (`-32022`, `-32020`, `-32601`) means "modern server, retry", anything
else means fall back to `initialize`. A 2026-07-28 client that leaves out
`_meta` fields gets `400` + `-32602`: send `protocolVersion` and
`clientCapabilities` on every request.

### Server identity (serverInfo) and icon

`initialize`, `server/discover` and the `_meta` of 2026-07-28 results report
`state.server_info` as `serverInfo`. It is set through
`include/asio_full_mcp/server_identity.hpp` (`ServerIdentity`: `name`,
`version`, optional `title`, `website_url`, `icons`; empty optional fields are
left out). Who decides, highest first:

1. the application: `asio_full_mcp::set_server_identity({...})` in `main()`
   before `run_server()`; applied after all plugins, so it always wins (the
   last call wins). `examples/standalone` and
   `examples/conformance_server` do this;
2. a plugin: `state.set_server_identity({...})` while it registers; the
   first plugin that sets one wins (plugins run in registration order),
   later calls return `false` and change nothing;
3. the library default: name `asio-full-mcp`, version
   `ASIO_FULL_MCP_VERSION`.

```cpp
// in a plugin's register function
state.set_server_identity({.name = "weather-station", .version = "2.3.4", .title = "Weather Station"});

// or in your own main(), overriding every plugin
int main(int argc, char* argv[]) {
    asio_full_mcp::set_server_identity({.name = "my-server", .version = "1.2.0"});
    return asio_full_mcp::run_server(argc, argv);
}
```

The library's own version is in the generated, installed header
`asio_full_mcp/version.hpp`: `ASIO_FULL_MCP_VERSION` (`"0.1.0"`, the CMake
project version), `ASIO_FULL_MCP_VERSION_MAJOR/_MINOR/_PATCH` and
`asio_full_mcp::library_version()`. The outbound User-Agents
(`https_client.hpp` default `asio-full-mcp/1.0`, CIMD fetches
`asio-full-mcp-oauth/1.0`) identify the library and are not tied to the
server identity.

An icon goes into `ServerIdentity::icons` as `data:` URIs (standard
base64), so it works on every transport without a public URL; a plugin can
also serve the files, e.g. at `/icon.svg` and `/favicon.ico`, with
`static_content_route()` (`http_routes.hpp`).

### Session lifecycle (HTTP, session tracking on)

1. `POST /mcp` with `initialize` and no `Mcp-Session-Id`: the server
   creates a session (subject to the rate limit and `MCP_MAX_SESSIONS`) and
   returns its id in the `Mcp-Session-Id` response header.
2. Every later request must send that header. Missing → `400`;
   unknown/expired → `404`, which tells the client to re-initialize.
3. `notifications/initialized` marks the session initialized.
4. `DELETE /mcp` with the header ends the session; sessions also expire
   after 30 minutes without activity.

A WebSocket connection is one session for its whole life (no header). A
stdio process is one session; it ends when stdin closes, after the
responses to requests still running have been written.

### Streaming tool calls

A tool with `.streams_progress = true` (see
`examples/example_server/plugins/slow_countdown_tool_plugin.cpp`) reports progress with
`co_await ctx.report_progress(progress, total, message)`. Progress is sent
only when the client asked for it: the request carries
`params._meta.progressToken` (a string or an integer), in either protocol
revision. Each `notifications/progress` echoes that token with its exact JSON
type. Without a token `report_progress()` does nothing and the tool runs
normally, so a plugin never has to check. `progress` must increase from one
call to the next; a value that does not is dropped.

With a token, over HTTP the answer becomes a chunked `text/event-stream`:
`notifications/progress` events, then the result, on the stream of the
request they belong to (2026-07-28 too). Without a token the answer is plain
JSON. Over WebSocket and stdio, progress messages are extra frames/lines
before the response. A 2026-07-28 retry after an `InputRequiredResult` is a
new request: its progress uses the token in the retry's own `_meta`.

### Logging (log messages to the client)

A tool sends log messages with one call, whatever the client's protocol
revision (`asio_full_mcp/logging.hpp`, spec `server/utilities/logging`):

```cpp
co_await ctx.log(LogLevel::info, "Heater switched on");                 // data: any JSON
co_await ctx.log(LogLevel::warning, {{"temperature", 101.5}}, "sensor");  // optional logger name
```

Levels are the eight RFC 5424 severities, `debug` < `info` < `notice` <
`warning` < `error` < `critical` < `alert` < `emergency`. A message becomes
a `notifications/message` (`{"level", "logger", "data"}`) only when the
client asked for that level or a lower one; otherwise `log()` does nothing,
so a plugin never has to check:

| Revision | How the client asks | Without it |
|---|---|---|
| 2025-11-25 and older (session) | `logging/setLevel` `{"level": "info"}` (answer `{}`; an unknown level gets `-32602`); applies to the session's later tool calls | no log messages (the spec leaves the default to the server; this library sends none until asked) |
| 2026-07-28 (no session) | `_meta` `io.modelcontextprotocol/logLevel` on the request itself | no log messages (spec MUST) |

Like progress, log messages travel on the stream of the request they belong
to: over HTTP the `tools/call` answer becomes a `text/event-stream` on the
first message (a call that logs nothing stays plain JSON), over WebSocket and
stdio they are extra frames/lines before the response. `initialize` and
`server/discover` advertise the `logging` capability. Never put secrets or
personal data into log messages: the client may show or store them.

### Asking the user (elicitation)

A tool asks the user with one call, whatever the client's protocol revision:

```cpp
ElicitResult answer = co_await ctx.elicit("What is your name?", {
    {"type", "object"},
    {"properties", {{"name", {{"type", "string"}, {"title", "Your name"}}}}},
    {"required", json::array({"name"})}
});
if (answer.accepted()) { /* answer.content["name"] */ }
```

Act only on `accept`: `decline`, `cancel`, `unsupported` and `input_required`
all mean "no answer". Ask before changing anything (see 2026-07-28 below).
The library picks the mechanism per request:

| Request revision | Mechanism | Client must declare |
|---|---|---|
| 2025-11-25 and older (session) | `elicitation/create` sent mid-call, the call waits for the answer | `capabilities.elicitation` in `initialize` |
| 2026-07-28 (no session) | `InputRequiredResult`; the client retries the call with the answer | `elicitation` in this request's `_meta` `io.modelcontextprotocol/clientCapabilities` |

A 2026-07-28 client never gets `elicitation/create`, an older one never an
`InputRequiredResult`. Without the capability `elicit()` returns
`unsupported` at once in both.

**2025-11-25 and older.** The server sends an `elicitation/create` request to the client, which shows
the question (Hermes: in the chat) and sends back a JSON-RPC response with
`action` `accept` (plus `content`), `decline` or `cancel`. The schema is a
flat object of string, number, integer, boolean or enum fields; an accepted
answer is checked against it. `ctx.can_elicit()` says whether the client can
be asked at all: it must declare `capabilities.elicitation` in `initialize`
and the transport must carry it. Otherwise `elicit()` returns `unsupported`
at once, so a tool must decide what to do without an answer.

- **HTTP** (with sessions): for such clients a `tools/call` may answer as an
  event stream; it starts when the tool sends its first message, so calls
  that don't ask still get plain JSON. The question is an SSE event; the
  client answers with a separate `POST /mcp` (same `Mcp-Session-Id`), which
  gets `202`. Answers from another session are ignored. While waiting, the
  stream sends `: keepalive` comments every `MCP_SSE_KEEPALIVE_SECONDS`.
- **stdio** and **WebSocket**: question and answer are lines / text frames
  on the same connection; messages are handled concurrently, so a waiting
  tool doesn't block reading the answer. When stdin or the socket closes,
  open questions end as `cancel`.

The wait ends after 10 minutes, at shutdown, or on an invalid answer, all as
`cancel`.

**2026-07-28: multi round-trip requests** (`input_required.hpp`, spec
`basic/patterns/mrtr`). On the first `tools/call`, `elicit()` returns
`input_required` at once; the tool returns without acting and the server
replaces its result with

```json
{"resultType": "input_required",
 "inputRequests": {"elicit-1": {"method": "elicitation/create",
   "params": {"mode": "form", "message": "...", "requestedSchema": {...}}}},
 "requestState": "<sealed>"}
```

The client asks the user and sends the call again (new JSON-RPC id, same
name and arguments) with `inputResponses: {"elicit-1": {"action": ..., "content": ...}}`
and the `requestState` unchanged. The tool runs again from the start and
`elicit()` now returns that answer (checked against the schema as above;
an invalid one is `cancel`). A retry without the answer is asked again.
A tool that asks again after an answer gets one more round trip
(`elicit-2`, ...; at most 8 questions per call); earlier answers travel in
the state. Every question still open when the tool returns goes into the
SAME `InputRequiredResult`, so independent questions cost one round trip
(see "Sampling, roots and several questions" below).
Answers count when they come with the state of the round that asked them;
an answer the client sends without having been asked is ignored and the
question is asked (unless the request sets `require_asked = false`).
An `inputResponses` value that is not an object is `-32602`.

No session and no server-side store: `requestState` is AES-256-GCM sealed
(opaque, tamper-evident) under a key derived from `MCP_OAUTH_TOKEN_KEY`
(a random per-process key without it, so then state only works on the
instance that issued it, until restart). It is bound to the caller (hash of
the access token's subject, else of the bearer token), the tool name, a
hash of the arguments and of each question, and expires after 10 minutes.
Prompts can ask the same way under 2026-07-28 (`prompts/get` answers with an
`InputRequiredResult`; the state is bound to the prompt name and arguments).
A wrong, tampered, expired or foreign state is rejected with `-32602`
before the tool runs. It is not single-use: within those 10 minutes the
same caller can repeat the same confirmed call.

**Sampling, roots and several questions** (`client_input.hpp`). Besides
`elicit(message, schema, key = "")` a handler (tool or prompt) can call
`sample(params, key)` (`sampling/createMessage`: accepted `content` is the
client's `CreateMessageResult`), `list_roots(key)` (`roots/list`: accepted
`content` is `{"roots": [...]}`), or `ask({InputRequest...})` for several
at once (one result per request, in order). `key` names the question in
`inputRequests`/`inputResponses` (default: `elicit-<n>`, `sample-<n>`,
`roots-<n>`, n = position of the request in the run). `ctx.can_ask(method)`
says whether this request can carry a question of that method:

| | 2025-11-25 and older (session) | 2026-07-28 |
|---|---|---|
| `elicit()` in a tool | `elicitation/create` | MRTR, if `_meta` declares form elicitation |
| `sample()` in a tool | `sampling/createMessage` sent mid-call, the call waits for the answer (like `elicitation/create`), if `initialize` declared `sampling` | MRTR, if `_meta` declares `sampling` |
| `list_roots()` | `roots/list` sent mid-call, the call waits for the answer (like `sampling/createMessage`), if `initialize` declared `roots` | MRTR, if `_meta` declares `roots` |
| any question in a prompt | `unsupported` | MRTR on `prompts/get` |
| `ask({...})` | one after the other, as above | one round trip with every open question |

A method the client did not declare is never put into `inputRequests`
(spec MUST); the handler gets `unsupported` for it.

Example: `examples/example_server/plugins/greet_me_tool_plugin.cpp`. A
tool that confirms a risky action the same way must return without acting
while the answer is open (`input_required` on the first 2026-07-28 run):
nothing happens before a confirmed retry.

### Change notifications (list_changed and resource updates)

Registering or removing a tool, resource or prompt publishes
`notifications/{tools,resources,prompts}/list_changed` through the
`NotificationHub`. Plugins can also publish themselves, from any thread and
through a `const McpServerState&`:
`state.notify_resource_updated(uri)` (the content of a resource changed,
e.g. a new device reading) and `state.notify_{tools,prompts,resources}_list_changed()`
(a list changed without a registry call). Who receives what:

| | 2025-11-25 and older (session) | 2026-07-28 |
|---|---|---|
| How a client listens | `GET /mcp` stream (HTTP); its connection (WebSocket, stdio) after `initialize` | `subscriptions/listen`: a POST answered with an SSE stream (HTTP), or a request on the connection (stdio, WebSocket) |
| List changes | all three, always | only the types the request asked for (`toolsListChanged`, `promptsListChanged`, `resourcesListChanged`) |
| `notifications/resources/updated` | for the URIs the session subscribed to with `resources/subscribe` (exact match, until `resources/unsubscribe` or the session ends; HTTP: on a `GET /mcp` stream that sends the session's `Mcp-Session-Id`) | for the URIs in `resourceSubscriptions` (exact match); `resources/subscribe` is `-32601` |
| Advertised | `initialize`: `listChanged: true`, `resources.subscribe: true` | `server/discover`: `listChanged: true`, `resources.subscribe: true` |

A `subscriptions/listen` stream starts with
`notifications/subscriptions/acknowledged` (the filter the server honors);
every message on it carries `_meta["io.modelcontextprotocol/subscriptionId"]`
= the request's id. The client ends it by closing the HTTP stream, or on
stdio/WebSocket with `notifications/cancelled` naming the request (no
response). At shutdown the server ends it with the response
`{resultType: "complete"}` before closing. Limits: open listen streams of
all transports together are capped by `MCP_MAX_SESSIONS` (HTTP `503` +
`Retry-After`, stdio/WebSocket `-32000`), 16 per stdio/WebSocket
connection, at most 256 resource URIs per subscription; each HTTP listen
POST also counts against `MCP_STATELESS_MAX_PER_MINUTE`, and idle streams
send `: keepalive` every `MCP_SSE_KEEPALIVE_SECONDS`. The bearer token is
checked when the stream is opened, like `GET /mcp`; a stream outlives the
token's expiry. Progress and log messages stay on the stream of the
request they belong to.

Registries are **not thread-safe**. Plugins register at startup, before any
worker thread runs, which is safe. Changing a registry later (e.g.
`remove_tool` from a tool handler) is only safe with `--threads 1`; with
more threads, add locking to the registries first.

### WebSocket

`/mcp` accepts `Upgrade: websocket` on the plain and the TLS listener.
`run_http_protocol_loop()` admits it like an `initialize`, then hands the
stream to `ws_transport.cpp`. Each text frame is one JSON-RPC message;
responses, progress and change notifications come back as text frames.

### Transport differences

The WebSocket and stdio transports share `run_message_loop()` and
`handle_rpc_text()` in `rpc_session.cpp`; every transport takes the
elicitation, sampling and roots decisions from the capabilities the dispatcher records on
`initialize` (`session_can_elicit()`, `session_can_request()`). HTTP frames messages itself, because HTTP status codes
and the session header are part of the protocol there. The visible
differences:

- **Notifications** (no `id`): HTTP answers `202` without calling the
  dispatcher; WebSocket and stdio pass them to the dispatcher and send no
  reply. The dispatcher currently handles no notification methods, so the
  effect is the same. If you add notification handling to the dispatcher,
  also call it from `handle_mcp_post()`.
- **`notifications/initialized`** marks the session initialized only over
  HTTP.

### Graceful shutdown

On `SIGINT`/`SIGTERM` the acceptor closes, open connections get up to 5
seconds to finish, then whatever is still open is force-closed and
`run_server()` returns 0.

---

## Extending: plugins

A plugin is a `.cpp` file that defines `void register_xxx(McpServerState&)`
and calls `REGISTER_MCP_PLUGIN("xxx", register_xxx);` once; the string is the
plugin's name in `MCP_DISABLED_PLUGINS`. Definitions are passed as C++20
designated initializers (`.name = ...`), so every field is labelled; fields
with a default (`.streams_progress`, `.annotations`, `.listed`) may be left
out. Plugins include the public API from `include/asio_full_mcp/`
(`#include "asio_full_mcp/plugin_registry.hpp"`). Add the file to a plugin
library: `mcp_example_plugins` in `CMakeLists.txt` for experiments, or an
application's own project like `examples/standalone/` (its own
`CMakeLists.txt` with an `asio_full_mcp_add_plugin(<name> SOURCES ...)`, its
`main.cpp` and tests), linked with the application's `main.cpp` into the
binary by `asio_full_mcp_add_server(<server> PLUGINS <name> SOURCES main.cpp)`
and into its tests by `asio_full_mcp_add_test()`. Nothing else changes:
`build_default_server()` runs every linked plugin.

Reference plugins to copy from: `examples/example_server/plugins/`, one file
per extension point (tool, progress, elicitation, sign-in, resources,
prompts; table in [Bundled plugins](#bundled-plugins)). The example server
there (`examples/example_server/`: `main.cpp` + `plugins/`) is also the
layout to copy for an application of your own: its main and its plugins in
one folder.

### A tool

`examples/example_server/plugins/my_tool_plugin.cpp` (and add it to `mcp_example_plugins`):

```cpp
#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

namespace {

void register_my_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "my_tool",
        .description = "Description shown to the model in tools/list",
        .input_schema = {
            {"type", "object"},
            {"properties", {{"text", {{"type", "string"}}}}},
            {"required", json::array({"text"})}
        },
        .handler = [](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
            // args already match the schema: "text" exists and is a string.
            co_return ToolRegistry::make_text_result("got: " + args["text"].get<std::string>());
        },
        // Optional hints for clients (MCP tool annotations); see below.
        .annotations = {.title = "My tool", .read_only = true, .destructive = false, .idempotent = true, .open_world = false}
    });
}

} // namespace

REGISTER_MCP_PLUGIN("my_tool", register_my_tool);
```

The dispatcher validates arguments against the schema before the handler
runs (`schema_validation.hpp`): missing or mistyped arguments come back to
the model as `Invalid arguments: ...`.

#### Required client capabilities

A tool that can't work without a client capability (e.g. it asks the
client's model via sampling) declares it; the dispatcher checks it before
the handler runs, by top-level name:

```cpp
state.tools.register_tool({
    .name = "summarize_with_client_llm",
    // ... description, input_schema, handler ...
    .required_client_capabilities = {{"sampling", json::object()}}
});
```

A client that did not declare it gets `MissingRequiredClientCapabilityError`
instead of a result:
`{"code": -32021, "message": "Server requires the sampling capability for this request", "data": {"requiredCapabilities": {"sampling": {}}}}`.
For 2026-07-28 requests the declared capabilities are the request's `_meta`
`clientCapabilities` and the HTTP status is `400`; for 2025-11-25 and older
sessions they are the `capabilities` from `initialize`, and the error comes
in a `200` response like every JSON-RPC error of a session (a request
without a session has declared nothing). A tool that needs a capability
only in some cases checks and throws from its handler, before acting:

```cpp
json missing = missing_client_capabilities({{"roots", json::object()}}, ctx.request().client_capabilities);
if (!missing.empty()) throw MissingRequiredClientCapability(missing);  // -> -32021, data.requiredCapabilities
```

(A streaming tool that has already sent progress gets the error on its
event stream with `200`.) Tools without the field are not checked.

`ToolAnnotations` (optional) become the tool's `title` and `annotations` in
`tools/list`: `read_only`, `destructive`, `idempotent`, `open_world`
(`readOnlyHint`, ...). Clients use them to decide what needs the user's
confirmation; ChatGPT treats every tool without `read_only = true` as a
write action. Unset hints are left out (the spec defaults then apply: not
read-only, destructive, not idempotent, open world), so mark read-only tools. Name all
five `ToolAnnotations` fields in declaration order: they have no default, so
with `-Wextra` GCC warns about skipped ones.

### A resource

```cpp
void register_my_resource(McpServerState& state) {
    state.resources.register_resource({
        .uri = "my-scheme://static/thing", .name = "Display Name", .description = "Description", .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "text/plain", "contents");
        }
    });
    // Parameterized: {var} placeholders
    state.resources.register_template({
        .uri_template = "my-scheme://items/{item_id}", .name = "Item", .description = "Description", .mime_type = "application/json",
        .reader = [](const std::string& uri, const ResourceVariables& vars) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "application/json", vars.at("item_id"));
        },
        // Optional: suggestions per {var} for completion/complete
        .completions = {{"item_id", complete_from({"item-1", "item-2"})}}
    });
}
REGISTER_MCP_PLUGIN("my_resource", register_my_resource);
```

A URI that no resource or template matches is answered with `-32002`
(2025-11-25) or `-32602` (2026-07-28), both with `data.uri`.

### A prompt

```cpp
void register_my_prompt(McpServerState& state) {
    state.prompts.register_prompt({
        .name = "my_prompt", .description = "Description",
        .arguments = { {.name = "arg_name", .description = "Argument description", .required = true,
                        .completion = complete_from({"alpha", "beta"})} },  // .completion optional
        .handler = [](const PromptArgumentsMap& args, const ToolContext& ctx) -> net::awaitable<PromptResult> {
            PromptResult result;
            result.messages.push_back(PromptMessage::user_text("..."));
            co_return result;
        }
    });
}
REGISTER_MCP_PLUGIN("my_prompt", register_my_prompt);
```

Argument completion (`completion/complete`, both revisions): a prompt
argument's `.completion` or a template's `.completions` entry is a
`CompletionHandler` coroutine `(value, context, ctx)` returning suggestions
ranked by relevance (`context` = the arguments already filled in, `ctx` the
request context incl. bearer token). `complete_from({...})` offers fixed
options by case-insensitive prefix. The library sends at most 100 values
with `total`/`hasMore`, answers `-32602` for an unknown prompt, template or
argument, and advertises the `completions` capability only while at least
one handler is registered (otherwise the method stays unknown, `-32601`).

### An HTTP page

Besides `/mcp`, a plugin can serve plain HTTP pages (a front page at `/`,
documentation; the core's OAuth sign-in pages work this way). The handler gets the request, the TCP peer address and
whether this hop is TLS, and returns the complete response. Paths match
exactly, without the query string; `/mcp` is reserved; unknown paths get a
`404` listing the available ones.

```cpp
void register_status_page(McpServerState& state) {
    state.http_routes.register_route({
        .path = "/status",
        .handler = [](const HttpRouteRequest& r) -> net::awaitable<http::response<http::string_body>> {
            http::response<http::string_body> res{http::status::ok, r.req.version()};
            res.set(http::field::content_type, "text/plain; charset=utf-8");
            res.body() = "ok";
            co_return res;
        },
        // .listed = false keeps the path out of the 404 answer (e.g. /stats)
    });
}
REGISTER_MCP_PLUGIN("status_page", register_status_page);
```

Pass the client-controlled `Host` header through `safe_host()` before
putting it into a URL; behind a proxy use `client_host()` /
`client_used_https()` from `trusted_proxy.hpp`.

### Protecting /mcp with OAuth

MCP clients such as Claude and ChatGPT connectors sign users in with OAuth
2.1 (MCP spec 2025-06-18 and later). The core has both halves: the resource
server (`mcp_auth.hpp`, below) and an authorization server that any plugin
turns on with its own sign-in check ([next section](#adding-sign-in-oauth-to-a-plugin)).
A plugin that gets tokens elsewhere (an external authorization server)
uses only the resource server:

```cpp
void register_my_auth(McpServerState& state) {
    enable_mcp_auth(state, McpAuthConfig{
        /* validate_token */ [](std::string_view token) { return is_valid(token); },
        /* authorization_server */ "",   // "" = this server, at the origin the client used
        /* scopes_supported */ {"my-scope"},
        /* resource_name */ "My service",
    });
}
```

Then:

- `/mcp` (every method) and WebSocket upgrades without a valid
  `Authorization: Bearer` token get `401` with
  `WWW-Authenticate: Bearer resource_metadata="https://<host>/.well-known/oauth-protected-resource"`
  (plus `error="invalid_token"` when a token was sent but rejected), which
  starts the client's sign-in.
- `GET /.well-known/oauth-protected-resource` (and `.../mcp`) returns the
  metadata: the resource URL and the authorization server.
- Plugin pages stay public; `validate_token` runs on every `/mcp` request,
  so keep it fast and non-blocking.

URLs are built from the host the client used (`X-Forwarded-Host` /
`X-Forwarded-Proto` behind a trusted proxy, see `MCP_TRUST_PROXY`).

### Adding sign-in (OAuth) to a plugin

The core's authorization server (`asio_full_mcp/oauth_provider.hpp`) does registration
(also client metadata URLs), the sign-in page, PKCE, codes, tokens and
refresh, and protects `/mcp`. The plugin supplies what only it knows: the
form fields and a `verify()` that checks them. Working example:
`examples/example_server/plugins/oauth_demo_plugin.cpp` (`MCP_EXAMPLE_OAUTH_PASSWORD=...
MCP_OAUTH_TOKEN_KEY=$(openssl rand -hex 32) build/mcp_example_server --port 8080`).

```cpp
#include "asio_full_mcp/oauth_provider.hpp"

void register_my_service(McpServerState& state) {
    mcp_oauth::OAuthProvider provider;
    provider.scope = "my-service";
    provider.display_name = "My service";
    provider.fields = {
        {"username", "Account e-mail", "email", "username", 254, ""},
        {"password", "API key", "password", "off", 512, ""},
    };
    provider.verify = [](const mcp_oauth::SignInForm& form) -> net::awaitable<mcp_oauth::SignInResult> {
        // check form.at("username") / form.at("password") against your service (may co_await)
        if (!ok) co_return {mcp_oauth::SignInOutcome::rejected, json::object(), ""};
        co_return {mcp_oauth::SignInOutcome::ok, {{"account", form.at("username")}}, ""};
    };
    provider.texts.heading = "My service";               // page wording, all optional
    provider.texts.connect_target = "your account";
    mcp_oauth::enable_oauth_server(state, std::move(provider));

    state.tools.register_tool({
        .name = "whoami",
        .description = "...",
        .input_schema = schema,
        .handler = [](const json&, const ToolContext& ctx) -> net::awaitable<json> {
            auto subject = mcp_oauth::signed_in_subject(ctx);   // what verify() returned
            if (!subject) co_return ToolRegistry::make_text_result("Not signed in.", true);
            co_return ToolRegistry::make_text_result(subject->value("account", ""));
        },
    });
}
```

- `verify()` gets every field non-empty and within its `max_bytes` (the
  core answers empty or too long input itself). It runs on the I/O thread:
  `co_await` network calls, never block. `rejected` and `unavailable` keep
  the user on the page with `texts.rejected` / `texts.unavailable`, or with
  `SignInResult::message` when set.
- The subject must be a JSON object. It is sealed into the code and the
  access and refresh tokens (AES-256-GCM, `MCP_OAUTH_TOKEN_KEY`), so the
  server stores nothing; keep it small. It may hold credentials the tools
  need (e.g. an API key of the service the plugin calls). A
  refresh keeps the subject; `verify()` runs only at sign-in.
- One provider per server. Plugin pages (`/`, docs) are registered as
  usual with `http_routes`; set `provider.documentation_path` to advertise
  one as `service_documentation`.
- Optional one-click demo: set `provider.demo = mcp_oauth::DemoSignIn{available,
  subject}` and the sign-in page shows a button (`texts.demo_button_label`,
  default "Try the demo"; `texts.demo_note_html` next to it) that posts the
  same `/authorize` form with `demo=1` and no credentials (plain form, no
  JavaScript, same CSP). The core mints a random identity per click and
  seals `subject(identity)`; the sign-in rate limit applies.
  `provider.accept_subject` (optional) refuses sealed subjects at `/mcp`
  (`401`) and `/token` (`invalid_grant`), e.g. demo tokens without an
  identity.
- Tokens: access 1 hour, refresh 30 days (renewed on every refresh), code
  10 minutes and single use. Credentials are accepted only over HTTPS (or
  from loopback); sign-in POSTs are rate limited (`MCP_OAUTH_LOGIN_*`).

### Bundled plugins

The plugin name (for `MCP_DISABLED_PLUGINS`) is the string given to
`REGISTER_MCP_PLUGIN`; it must match exactly. Names that match no plugin are
ignored.

| File | Plugin name | Registers |
|---|---|---|
| `examples/example_server/plugins/multiply_tool_plugin.cpp` | `multiply` | `multiply` tool (smallest example) |
| `examples/example_server/plugins/slow_countdown_tool_plugin.cpp` | `slow_countdown` | `slow_countdown` tool (progress streaming) |
| `examples/example_server/plugins/greet_me_tool_plugin.cpp` | `greet_me` | `greet_me` tool (asks the user for their name: elicitation) |
| `examples/example_server/plugins/oauth_demo_plugin.cpp` | `oauth_demo` | Only with `MCP_EXAMPLE_OAUTH_PASSWORD`: sign-in (OAuth) with a demo login, `whoami` tool; protects `/mcp` |
| `examples/example_server/plugins/server_resources_plugin.cpp` | `server_resources` | `config://server/settings`, `status://system/uptime` |
| `examples/example_server/plugins/service_logs_plugin.cpp` | `service_logs` | `logs://service/{service_name}` template + `diagnose_service` prompt |
| `examples/conformance_server/plugins/conformance_plugin.cpp` | `conformance` | Only in `mcp_conformance_server`: the official conformance suite's `test_*` tools, `test://` resources and template, `test_*` prompts ([Conformance](#conformance-official-mcp-test-suite)) |

---

## Authentication: OAuth 2.1

A plugin that turns on the core's authorization server
([Adding sign-in (OAuth) to a plugin](#adding-sign-in-oauth-to-a-plugin))
gives users a sign-in that MCP apps (Claude, ChatGPT, Claude Code, ...)
run by themselves: users add `https://<server>/mcp` to their app and sign
in once; no keys are copied by hand.

1. The client calls `/mcp`, gets `401`, and follows the metadata to this
   server: `/.well-known/oauth-protected-resource` →
   `/.well-known/oauth-authorization-server`.
2. `POST /register` (dynamic client registration, RFC 7591): the client
   lists its redirect URIs (https, or http on localhost) and gets a
   `client_id`. Or the client skips this and uses an https URL as its
   `client_id` (Client ID Metadata Document): the server fetches the JSON
   there (name, redirect URIs) when the user signs in, and the sign-in page
   shows that URL's domain. The fetch is SSRF-safe: https on port 443,
   public IP addresses only (checked on the resolved address actually
   connected to), no redirects, 8 KB, 5 s deadlines, cached 5 minutes
   (failures 1 minute).
3. The user's browser opens `GET /authorize`: the sign-in page shows the
   plugin's form fields; the plugin's `verify()` checks them, then the
   server redirects back to the client with a one-time code (valid 10
   minutes). An optional "Try the demo" button (`DemoSignIn`) signs in
   without credentials: the server mints a random demo identity per click
   and seals it into the subject. Demo sign-ins are limited per client like
   any sign-in, and globally by `MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE`
   instead of the global sign-in limit.
4. `POST /token` exchanges the code and the PKCE verifier (S256, required)
   for an access token (1 hour) and a refresh token (30 days, renewed on
   every refresh).
5. Per tool call, the plugin reads the subject its `verify()` returned from
   the access token (`signed_in_subject(ctx)`).

Nothing is stored on the server: client ids, codes and tokens are JSON
claims sealed with AES-256-GCM under `MCP_OAUTH_TOKEN_KEY` (`oauth/crypto.hpp`),
and a `typ` claim keeps the kinds apart. The only state is the list of
used codes, so each code works once. Changing `MCP_OAUTH_TOKEN_KEY` signs
everyone out. stdio has no sign-in, so tools that need a signed-in subject
work only over HTTP and WebSocket.

Where in the code: `src/oauth/*` (protocol, endpoints, sign-in page, CIMD)
behind the public `oauth_provider.hpp`.

### Sign-in page protection (core, `oauth/pages.hpp` and `oauth/server.hpp`)

- Sign-in POSTs are rate limited per client and globally (`429` +
  `Retry-After`); registrations too (30 per client per hour).
- Over plain HTTP, credentials and token requests are accepted only from
  loopback.
- An unknown client or unregistered redirect URI gets an error page, never a
  redirect.
- Bodies over 16 KB get `413`; each form field has a length cap (`SignInField::max_bytes`).
- Pages carry `Cache-Control: no-store`, a restrictive CSP (the sign-in
  form may only post to this server and redirect to the client's origin),
  `X-Frame-Options: DENY` and `Referrer-Policy: same-origin` (no `Referer`
  to other sites; `no-referrer` would make browsers send `Origin: null`, see
  [Security](#security-dns-rebinding-protection)).

### Public deployment (a tunnel or another local proxy)

With `MCP_TRUST_PROXY=1` and the proxy on the same machine, a request that
reached the proxy over plain HTTP is redirected to `https://` (`GET`/`HEAD`,
`301`) or refused (`403`), and rate limits use the real client IP. Set
`MCP_ALLOWED_HOSTS` to the public host name, or every request is refused
with `403 Host not allowed` ([Security](#security-dns-rebinding-protection)).

---

## Testing

`asio_full_mcp::testing` is the library's test support, installed and
exported with the package so applications test their plugins with it
(public API only; [`examples/standalone`](examples/standalone/README.md)
does, against the installed package):

- `asio_full_mcp/testing/test_framework.hpp`: a tiny self-registering
  framework (no external dependency): `TEST_CASE("...") { ... }` with
  `REQUIRE` / `REQUIRE_FALSE` / `REQUIRE_EQ`;
- the test runner's `main()` (`tests/support/test_main.cpp`, in the
  library): a test binary consists of `TEST_CASE`s only and exits non-zero
  when one fails;
- `asio_full_mcp/testing/test_helpers.hpp`: `asio_full_mcp::testing::make_server()` (a
  server from the linked plugins, optionally without some) and
  `asio_full_mcp::testing::dispatch()` (one JSON-RPC request through the dispatcher the
  transports use, with optional session, token and callbacks);
- `asio_full_mcp/testing/oauth_test_helpers.hpp`: `asio_full_mcp::testing::oauth::LoopbackServer`
  (a server on `127.0.0.1:<random port>` with a small HTTP client),
  `asio_full_mcp::testing::oauth::fake_provider()` (a sign-in without network), `TestKey`
  (a test token key), the authorization-code steps; it also raises the
  sign-in and session rate limits for the test process (all test requests
  come from 127.0.0.1);
- `asio_full_mcp/testing/access_tokens.hpp`:
  `asio_full_mcp::testing::make_access_token(subject, {.valid_for, .key_hex, .client})`
  (an access token exactly as `POST /token` issues it, for any subject: tests
  of a plugin with its own sign-in need no sign-in flow and no internal
  headers) and `asio_full_mcp::testing::access_token_subject(token)` (the
  subject of a valid, unexpired access token, the check `/mcp` makes); the
  key is `MCP_OAUTH_TOKEN_KEY` (set by `TestKey`) unless `key_hex` is given;
- `asio_full_mcp/testing/test_env.hpp`: `asio_full_mcp::testing::set_env`/`unset_env`
  (environment variables on POSIX and Windows).

Everything is in namespace `asio_full_mcp::testing`, the loopback server and
sign-in helpers in `asio_full_mcp::testing::oauth`. `TEST_CASE`, `REQUIRE`,
`REQUIRE_FALSE` and `REQUIRE_EQ` are macros without a prefix (a test binary
uses one test framework).

```cpp
asio_full_mcp::testing::oauth::TestKey key;  // MCP_OAUTH_TOKEN_KEY for this test
const std::string token = asio_full_mcp::testing::make_access_token({{"account", "acc-1"}});
json r = asio_full_mcp::testing::dispatch(*state, call, {.bearer_token = token});
// in the tool: signed_in_subject(ctx) == {"account": "acc-1"}
```

```cmake
asio_full_mcp_add_test(my_tests PLUGINS my_plugin SOURCES test_my_plugin.cpp)
```

The core tests use it too, plus internal headers (`src/`).

```bash
cmake --build build --target mcp_server_tests mcp_conformance_tests -j$(nproc)
./build/mcp_server_tests                         # core tests, PASS/FAIL per case
./build/mcp_conformance_tests                    # the conformance fixture plugin's tests
(cd build && ctest --output-on-failure)          # both
```

Run the tests with a clean environment (`env -i HOME=$HOME PATH=/usr/bin:/bin
./build/mcp_server_tests`, the same for `mcp_conformance_tests`) if your
shell exports server settings such as `MCP_DISABLE_WEBSOCKET`.

The test for a core header `X.hpp` (in `include/asio_full_mcp/` or `src/`)
is `tests/core/test_X.cpp`; end-to-end tests are
`tests/core/test_integration_<transport>.cpp` and start a real server on a
loopback port. An application's tests live in its own directory (e.g.
`examples/conformance_server/tests/`); the test map below lists the core
tests under `tests/core/`.

| Test file | Covers |
|---|---|
| `test_shutdown_coordinator.cpp` | Connection tracking, shutdown flag, force-close |
| `test_session_manager.cpp` | Ids, validation, termination, TTL, `MCP_MAX_SESSIONS` cap |
| `test_tool_registry.cpp`, `test_resource_registry.cpp`, `test_prompt_registry.cpp` | Register/find/list/remove, change callbacks, templates |
| `test_notification_hub.cpp` | Delivery to one/many subscribers, unsubscribe |
| `test_subscriptions.cpp` | 2026-07-28 `subscriptions/listen`: filter parsing and limits, acknowledgment/tag/graceful end, hub filtering and listen cap, `server/discover` and `initialize` capabilities; 2025-11-25 `resources/subscribe`/`unsubscribe` (bad URI, no session, 256 cap, `-32601` under 2026-07-28), only the subscribed session's stream gets `resources/updated` (stdio connection, `GET /mcp` with `Mcp-Session-Id`); stdio loop (only requested types, several subscriptions, `notifications/cancelled`, errors, graceful end at shutdown, no unsolicited list changes before `initialize`); HTTP stream (ack, filtered and tagged notifications, client close, shutdown, invalid filter, legacy request `-32601`, cap `503`); `GET /mcp` without a session: list changes only |
| `test_plugin_registry.cpp` | Applying plugins, disabling by name |
| `test_dispatcher.cpp` | JSON-RPC methods and errors, `json_string_or` |
| `test_server_identity.cpp` | Server identity: library default and version macro, plugin-set (first wins), application override through `build_default_server()`, empty fields, `initialize`/`server/discover` report it |
| `test_run_server.cpp` | `parse_server_options()`: defaults, every flag, invalid numbers / missing values / unknown flags ignored, last flag wins; `run_server(ServerOptions)`: exit code 1 for cert without key (and vice versa), a bad bind address, unreadable TLS files; a real start on the given port + bind address and stop on `SIGTERM` (exit code 0); DNS-rebinding settings from `ServerOptions` and the environment (default on, both host lists, env off, code wins) |
| `test_host_validation.cpp` | DNS-rebinding protection: Host/Origin parsing (ports, IPv6 brackets, case, empty, garbage), matching, `X-Forwarded-Host` only from a trusted proxy, on/off precedence and `MCP_ALLOWED_HOSTS` parsing, bounded sanitized log; over HTTP: allowed host 200, foreign host 403 (before OAuth, also pages and metadata), missing Host 400, foreign/`null` Origin 403, WebSocket upgrade checked, switched off = as before |
| `test_request_context.cpp` | 2026-07-28 request context from `_meta` vs. session, `server/discover`, `UnsupportedProtocolVersionError`, `serverInfo`/`resultType` in modern results, legacy results unchanged, `ctx.request()` in tools |
| `test_schema_validation.cpp` | Argument validation keywords |
| `test_rpc_session.cpp` | Shared message handling: parse errors, notifications, progress, bearer token, benign disconnect codes; `run_message_loop()` concurrency, drain before return, elicitation and cancel at end of input; `SessionScope` teardown |
| `test_logging.cpp` | Logging: level names/order, `notifications/message` shape; 2025-11-25 `logging/setLevel` (nothing before it, then that level and up, per session, bad level `-32602`); 2026-07-28 only with `_meta` `logLevel` (filtered by it, session level ignored, bad value `-32602`); `initialize`/`ping`/`logging/setLevel` `-32601` under 2026-07-28 and kept for 2025; the `logging` capability; over stdio/WebSocket core, HTTP with a session (SSE after setLevel, plain JSON before) and sessionless HTTP (SSE only with `logLevel`; removed methods `404`) |
| `test_progress.cpp` | Progress only with `_meta.progressToken`: token rule (string/integer kept with its JSON type, other types ignored), non-increasing values dropped, no token -> no progress and a normal result; over the message core (WebSocket/stdio), HTTP with a session, sessionless HTTP (SSE with a token, plain JSON without), and an MRTR retry reporting with its own token |
| `test_rate_limiter.cpp` | `RateLimiter`, client identity behind a proxy |
| `test_http_routes.cpp` | Plugin pages, `safe_host`, `/mcp?query` |
| `test_http_response.cpp` | Response builders: status, `Server`, `Content-Type`, caching headers, `Allow` on 405, `Location` on redirects, security headers |
| `test_mcp_auth.cpp` | 401 challenge, token check on every `/mcp` method and WebSocket upgrade, resource metadata |
| `test_integration_http.cpp` | HTTP end to end: sessions, tools, malformed input |
| `test_integration_ws.cpp` | WebSocket end to end, abrupt disconnects, shutdown; elicitation round trip on one socket, no question without the capability, close cancels the open question; a 2026-07-28 question as `InputRequiredResult`; a slow tool doesn't block a ping; concurrent writes stay whole frames |
| `test_stats.cpp` | Usage statistics with a test-local plugin: counting per tool and errors, plugin sections, sessions, local-only access (proxy headers or a remote peer get the normal 404, paths unlisted), `MCP_STATS=0`, log interval |
| `test_oauth_protocol.cpp` | OAuth rules: redirect URIs, registration, PKCE, code replay, refresh, expiry, token kinds, subject round trip, scope |
| `test_oauth_pages.cpp` | Form parsing, security headers, generic sign-in page |
| `test_oauth_server.cpp` | Core OAuth server with a fake provider over HTTP: provider scope and texts, verify ok / rejected / unavailable / custom message / invalid subject, field limits, subject in the tool call (also after refresh); the optional demo button hook and `accept_subject` |
| `test_elicitation.cpp` | Elicitation: capability rules, answers only from the asked session, answer mapping and schema check, shutdown; HTTP round trip with `greet_me` (question as SSE event, answer by POST, other session ignored), plain JSON for clients without the capability; sampling (2025-11-25): answer mapping (role + content, error = `cancel`, shutdown), stdio and HTTP round trips, no `sampling/createMessage` without the `sampling` capability; roots/list (2025-11-25): only to sessions that declared `roots`, error / malformed answer = `cancel`, stdio and HTTP round trips (other session ignored) |
| `test_mrtr.cpp` | 2026-07-28 questions with a test-local confirming tool and `greet_me`: never `elicitation/create` to 2026 / never MRTR to 2025, URL-mode only, retry without the answer, wrong/tampered/foreign/expired/mismatched `requestState` (tool never acts), key without `MCP_OAUTH_TOKEN_KEY`; several requests of all three kinds in one round under caller-chosen keys, partial answers, capability filter, unasked answers ignored by default, non-object answers `-32602`, duplicate keys, MRTR on `prompts/get` (state bound to prompt + arguments), 2025-11-25: sampling without the capability, roots and prompt questions `unsupported` |
| `test_mixed_revisions.cpp` | One server, a 2025-11-25 session client and a 2026-07-28 sessionless client at the same time (HTTP; stdio/WebSocket message loop): `initialize`/`ping`/`logging/setLevel` vs `-32601` + 404, `greet_me` as `elicitation/create` vs `InputRequiredResult`, one list change and one resource update on the GET stream (untagged) and the `subscriptions/listen` stream (tagged), log messages per revision, no cross-talk |
| `test_access_tokens.cpp` | Public test tokens: `make_access_token()` passes `/mcp` and carries the subject, expired / foreign-key tokens refused, explicit key, real sign-in tokens and the pre-change token fixture read back with `access_token_subject()`, refresh tokens are not access tokens, errors for a non-object subject and a missing or malformed key |
| `test_oauth_cimd.cpp` | Client metadata URLs, public-address filter, document checks, cache, sign-in with a URL client_id |
| `test_conformance_plugin.cpp` (`examples/conformance_server/tests/`) | The conformance fixtures: exactly the suite's tool/resource/prompt names, exact contents (text, image, audio, embedded resources, error), progress 0/50/100, the logging tools (three info messages after `logging/setLevel`; `test_logging_tool` silent without `_meta` `logLevel`), JSON Schema 2020-12 keywords kept in `tools/list`, the 2025-11-25 elicitation questions (defaults, enum variants), `test_sampling` (the suite's sampling request, error result without sampling), the 2026-07-28 input-required flows under the suite's keys (one round, two rounds, tampered `requestState`, streamed call, sampling, roots, three requests in one round, capability filter, answers sent up front, the prompt), `test_missing_capability` (`-32021` without sampling) |
| `test_meta_validation.cpp` | 2026-07-28 `_meta` validation (missing `_meta`/`protocolVersion`/`clientCapabilities` -> `-32602`, HTTP `400`; `clientInfo` optional; session-era requests unchecked) and required client capabilities (`required_client_capabilities`, thrown `MissingRequiredClientCapability` -> `-32021` with `data.requiredCapabilities`; HTTP `400` for 2026-07-28, `200` in 2025-11-25 sessions; stdio/WebSocket via `handle_rpc_text`) |
| `test_stateless_http.cpp` | Sessionless HTTP (2026-07-28): `tools/list`, `tools/call`, `server/discover` without `initialize` and without `Mcp-Session-Id`; progress on the request's SSE stream; unsupported version (`-32022`), header mismatch (`-32020`, base64 `Mcp-Name`), unknown method `404`, notification `202`, `GET`/`DELETE` `405`; the legacy session flow next to it; a question as `InputRequiredResult` and the retry |

---

## Conformance (official MCP test suite)

`mcp_conformance_server` (`examples/conformance_server/`) is the library
with one plugin, `conformance`, that registers the tools, resources and
prompts the official suite
([`@modelcontextprotocol/conformance`](https://github.com/modelcontextprotocol/conformance))
calls by name (`test_simple_text`, `test://static-text`,
`test_simple_prompt`, ...). It is a test fixture: never linked into
another server, never installed. Its own tests are `mcp_conformance_tests`.

Run both pinned suite versions locally (needs Node.js; the script starts
the server on `127.0.0.1:18610` with the `initialize` rate limits raised,
since the suite opens one session per scenario in parallel):

```bash
cmake --build build --target mcp_conformance_server -j$(nproc)
python3 .github/scripts/run_conformance.py build/mcp_conformance_server build/conformance-results
```

or one suite by hand against a running server:

```bash
MCP_INIT_MAX_PER_MINUTE=100000 MCP_STATELESS_MAX_PER_MINUTE=100000 \
  build/mcp_conformance_server --port 18610 --bind 127.0.0.1 &
npx -y @modelcontextprotocol/conformance@0.1.16 server --url http://127.0.0.1:18610/mcp \
  --suite active --spec-version 2025-11-25
npx -y @modelcontextprotocol/conformance@0.2.0-alpha.12 server --url http://127.0.0.1:18610/mcp \
  --requirements 2026-07-28
```

Current scores (scenarios passing; a scenario fails if any check fails):

| Revision | Suite version | Passing |
|---|---|---|
| 2025-11-25 | 0.1.16, active suite | 30 / 30 |
| 2026-07-28 | 0.2.0-alpha.12, frozen requirement set | 37 / 37 (the tasks extension and pending scenarios also run, not scored) |

Known failures (now only the not-scored 2026-07-28 ones), each with its reason, are listed in
[`expected-failures-2025-11-25.yml`](examples/conformance_server/expected-failures-2025-11-25.yml)
and
[`expected-failures-2026-07-28.yml`](examples/conformance_server/expected-failures-2026-07-28.yml).
The CI job `conformance` passes these files to the suite
(`--expected-failures`): it fails on any failure not listed (a regression)
and on a listed entry that passes now, so a change that fixes a scenario
removes its entry in the same pull request. A WARNING counts as a failure
there.

---

## Known limitations

- TLS and the stdio transport have no automated end-to-end tests (HTTP and
  WebSocket do, over plain TCP).
- Registries have no locking; change them at runtime only with
  `--threads 1` (see [Change notifications](#change-notifications-list_changed-and-resource-updates)).
- Expired sessions are pruned lazily (on create/validate), not by a
  background sweep.
- CLI parsing (`parse_server_options()`, `src/run_server.cpp`) is a small
  hand-written loop without `--help`; settings other than the flags
  (`ServerOptions`) are read from the environment where they are used
  rather than from one config struct.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

Copyright 2026 Ocenasek Labs, s.r.o.

Licensed under the [Apache License, Version 2.0](LICENSE). See [NOTICE](NOTICE)
for the attribution that redistributions must keep. Each source file carries
a short `SPDX-License-Identifier: Apache-2.0` line.

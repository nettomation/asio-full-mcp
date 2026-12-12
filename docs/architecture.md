<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Architecture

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
│   ├── run_server.hpp              # run_server(argc, argv), ServerOptions (incl. on_started/on_shutdown hooks), parse_server_options(), run_server(options)
│   ├── cookies.hpp                 # cookie_value(), set_cookie() + CookieOptions for plugin pages
│   ├── plugin_registry.hpp         # PluginRegistry + REGISTER_MCP_PLUGIN macro
│   ├── server_state.hpp            # McpServerState (everything below) + build_default_server()
│   ├── server_identity.hpp         # ServerIdentity: serverInfo name/version/title/icons, who wins
│   ├── tool_registry.hpp           # ToolRegistry, ToolDefinition, ToolContext (per-call context)
│   ├── typed_args.hpp              # typed tool arguments: ASIO_FULL_MCP_ARGS, schema_of<T>(), typed_handler<T>()
│   ├── schema.hpp                  # JSON Schema builder (schema::object/field/number/...)
│   ├── resource_registry.hpp       # ResourceRegistry: static resources + {var} URI templates
│   ├── prompt_registry.hpp         # PromptRegistry: prompt templates with arguments
│   ├── completion.hpp              # CompletionHandler, complete_from(): argument suggestions (completion/complete)
│   ├── http_routes.hpp             # HttpRouteRegistry: plain HTTP pages served by plugins
│   ├── http_response.hpp           # response builders + security headers (transport, OAuth, pages)
│   ├── static_files.hpp            # register_static_dir(): files from a folder on disk (MCP_STATIC_DIR)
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
│   ├── static_files.cpp            # static files: path guard, content types, ETag/304, small file cache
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
│   │   ├── app_ws_transport.hpp/.cpp   # application WebSocket endpoints (websocket_routes.hpp)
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
│   │   └── plugins/                # reference plugins, one file each (multiply, slow_countdown, greet_me, oauth_demo, echo_page, ws_echo, server resources, service logs)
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
| `include/asio_full_mcp/run_server.hpp`, `src/run_server.cpp` | The library's entry point, called from each application's own `main()`: `parse_server_options()` (CLI flags -> `ServerOptions`), `run_server(options)` (builds the server state, signal handler for graceful shutdown, starts the stdio loop or the TCP acceptor, runs the `io_context` on N threads) and `run_server(argc, argv)` (both in one). See [Your own main()](building.md#your-own-main-and-serveroptions). |
| `include/asio_full_mcp/server_state.hpp`, `src/server_state.cpp` | `McpServerState` bundles all registries, the session and shutdown managers and runtime flags. `build_default_server()` wires the registries' change callbacks to list_changed notifications and applies the enabled plugins (`PluginRegistry::apply_enabled`). |
| `include/asio_full_mcp/tool_registry.hpp` | `ToolDefinition` (name, description, input schema, `streams_progress`, handler, annotations, `required_client_capabilities`), `MissingRequiredClientCapability` + `missing_client_capabilities()`, `ToolRegistry` (thread-safe), `ToolHandle` (what `register_tool()` returns: `enable()`/`disable()`/`remove()` at runtime), and `ToolContext`: request id, shutdown flag, progress reporting, `elicit()`, `sample()`, `list_roots()`, `ask()`, `can_ask()` (questions to the client, `client_input.hpp`), `log()` (log messages to the client), session id, bearer token and `request()` (the `RequestContext`) for the current call. |
| `include/asio_full_mcp/typed_args.hpp`, `include/asio_full_mcp/schema.hpp` | Opt-in typed tool arguments (`ASIO_FULL_MCP_ARGS`, `schema_of<T>()`, `parse_args<T>()`, `typed_handler<T>()`) and a small JSON Schema builder; see [Typed arguments](extending.md#typed-arguments). |
| `include/asio_full_mcp/resource_registry.hpp` | Static resources and `{var}` URI templates (e.g. `logs://service/{service_name}`), `ResourceContent` (text or blob). |
| `include/asio_full_mcp/prompt_registry.hpp` | Named prompt templates with typed arguments; the handler returns role-tagged messages. |
| `include/asio_full_mcp/http_routes.hpp` | `HttpRouteRegistry`: plugins register an `HttpRouteDefinition` (path such as `/`, handler that returns a complete HTTP response, `listed`) with `register_route()`. Also `safe_host()` for building URLs from the client-controlled Host header, `static_content_route()` and `endpoint_not_found()` (the 404 listing the paths). |
| `include/asio_full_mcp/static_files.hpp`, `src/static_files.cpp` | Static files from a folder on disk: `register_static_dir()` mounts a folder at a prefix route, `run_server()` mounts `MCP_STATIC_DIR`; the path guard (`static_relative_path()`), content types, ETag/304 and the in-memory cache. See [Static files](static-files.md). |
| `include/asio_full_mcp/http_response.hpp`, `src/transport/http_response.cpp` | Every HTTP response starts here: `text_response()`, `json_response()` (with a `Caching` policy), `method_not_allowed()` (405 + `Allow`), `redirect()`, `set_security_headers()` (no caching, framing, sniffing or Referer; CSP). Sets the `Server` header; used by the transport, the OAuth server, `/stats` and plugin pages. |
| `include/asio_full_mcp/mcp_auth.hpp`, `src/mcp_auth.cpp` | Optional bearer-token protection of `/mcp` (OAuth 2.0 resource server). Off until a plugin calls `enable_mcp_auth()` (directly, or through `enable_oauth_server()`); then requests without a valid token get `401` + `WWW-Authenticate`, and the RFC 9728 metadata is served. See [Protecting /mcp with OAuth](extending.md#protecting-mcp-with-oauth). |
| `include/asio_full_mcp/oauth_provider.hpp`, `src/oauth/server.cpp` | Sign-in for a plugin (the API of the core OAuth 2.1 authorization server): `OAuthProvider` (scope, form fields `SignInField`, `verify()`, page texts `SignInTexts`, optional `DemoSignIn`), `enable_oauth_server()` (adds `/.well-known/oauth-authorization-server`, `/register`, `/authorize`, `/token` and calls `enable_mcp_auth()`), `signed_in_subject(ctx)` for tool handlers, `subject_from_access_token()`, `now_seconds()`. See [Adding sign-in (OAuth) to a plugin](extending.md#adding-sign-in-oauth-to-a-plugin). |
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
| `include/asio_full_mcp/logging.hpp` | `LogLevel` (the eight RFC 5424 levels), `parse_log_level()`, `log_level_name()`; see [Logging](extending.md#logging-log-messages-to-the-client). |
| `include/asio_full_mcp/dispatch.hpp`, `src/dispatcher.hpp/.cpp` | `dispatch_mcp_request()` (public): transport-independent JSON-RPC routing: `initialize`, `ping`, `logging/setLevel` (the last three not for 2026-07-28: `-32601`), `tools/*`, `resources/*`, `prompts/*`. Never throws (bad input becomes a JSON-RPC error). `check_mcp_request()`: the checks before any handler (request context, required client capabilities -> `-32021`), also used by 2026-07-28 HTTP to answer them with `400`. Also the JSON helpers `make_rpc_error()` and `json_string_or()` used by the transports. |
| `src/schema_validation.hpp` | `validate_tool_arguments()`: `type`, `required`, `properties`, `minimum`, `maximum`, `enum`; run by the dispatcher before every tool handler. |
| `src/input_required.hpp` | 2026-07-28 multi round-trip requests for `ctx.ask()` (and `elicit()`/`sample()`/`list_roots()`) in tools and prompts: the MRTR input callback (keys, capability filter, answers), `requestState` sealing and checks (caller, tool/prompt, arguments, question, expiry), `InputRequiredResult` with every open question. |
| `include/asio_full_mcp/client_requests.hpp` | `PendingClientRequests`: our `elicitation/create` requests waiting for the client's response (matched by id and session). |
| `include/asio_full_mcp/client_input.hpp` | `InputRequest` (elicitation, sampling, roots; caller-chosen key), `InputResult` (= `ElicitResult`), `client_supports_form_elicitation()`, `client_supports_input()`. |
| `src/rpc_session.hpp/.cpp` | The session core of the message-based transports (WebSocket, stdio): `run_message_loop()` (one coroutine per message, notification forwarding after `initialize`, cancel open questions and wait for running calls at end of input), `handle_rpc_text()` (parse, notification vs request, progress, elicitation, sampling and roots, 2026-07-28 `subscriptions/listen` and its `notifications/cancelled`), `make_serialized_sink()` (one write at a time), `SessionScope` (shutdown registration, notification and listen subscriptions and session, torn down in one fixed order), `is_benign_disconnect()`, `session_can_elicit()`, `session_can_request()`, `bearer_token_from()`. HTTP uses the token, progress, elicitation, sampling/roots, `SessionScope` and disconnect helpers (see [Transport differences](protocol.md#transport-differences)). Sharing this is what keeps WebSocket and stdio behaving the same. |
| `src/transport/http_transport.hpp/.cpp` | Streamable HTTP over plain TCP or TLS (templated over the stream type). The `.cpp` is the router: `run_http_protocol_loop()` (start reading here) reads each request with a deadline and hands it to one handler: bearer-token check, WebSocket upgrade hand-off, plugin pages or 404, `MCP-Protocol-Version` check, the `/mcp` handlers; HTTPS enforcement behind a proxy. The header lists the files below and declares `create_server_ssl_context()`; `listen_loop()` is public (`include/asio_full_mcp/http_listener.hpp`). |
| `src/transport/http_mcp_endpoint.hpp/.cpp` | The `/mcp` handlers: `handle_mcp_post()` (2026-07-28 requests without a session, with a per-request rate limit; otherwise the session lifecycle; dispatch, JSON or SSE answer), `handle_notification_stream()` (`GET`) and the 2026-07-28 `subscriptions/listen` stream (one SSE writer for both), `handle_mcp_delete()`; `admit_new_session()` (per-IP/global `initialize` rate limit, `MCP_MAX_SESSIONS`), also used for WebSocket upgrades. |
| `src/transport/http_sse.hpp/.cpp` | Chunked SSE framing (`format_http_chunk()`, events, keepalive comments, terminator) and `ToolCallReply`, which answers a tool call with plain JSON or starts an event stream on its first progress/elicitation message. |
| `src/transport/http_listener.cpp` | `listen_loop()`, the plain and TLS connection coroutines (TLS handshake deadline, shutdown registration, close) and `create_server_ssl_context()`. |
| `src/transport/http_stream.hpp` | `peer_address()`, `send_response()`, `kIsTlsStream`, `kMcpSessionHeader`: helpers over the connection stream shared by the HTTP files. |
| `src/transport/ws_transport.hpp/.cpp` | Completes the WebSocket handshake and runs `run_message_loop()` with one JSON-RPC message per text frame. |
| `src/transport/app_ws_transport.hpp/.cpp` | Application WebSocket endpoints (`include/asio_full_mcp/websocket_routes.hpp`): `serve_app_websocket()` runs a route's checks (same origin, connection limit, `authorize`), then serves the connection: one read loop calling `on_message` in order, one writer coroutine draining the send queue (with the byte cap) on the connection's strand, close 1001 at the start of the shutdown drain, `on_close` once. The router calls it for upgrades of registered paths before the MCP bearer check. |
| `src/transport/stdio_transport.hpp/.cpp` | Non-blocking stdin/stdout running `run_message_loop()` with one message per line: POSIX `stream_descriptor`; on Windows a reader thread with blocking `ReadFile` plus `WriteFile` (pipes there have no overlapped I/O). |
| `include/asio_full_mcp/common.hpp` | Includes for Boost.Asio/Beast, OpenSSL, nlohmann::json, and the aliases used everywhere. |
| `include/asio_full_mcp/env.hpp` | `env_long()` and `env_flag()`: every setting is parsed the same way (invalid = default). |
| `include/asio_full_mcp/utc_time.hpp` | `utc_tm()`: thread-safe UTC calendar time on POSIX (`gmtime_r`) and Windows (`gmtime_s`). |
| `src/rate_limiter.hpp` | Thread-safe sliding-window `RateLimiter` with a global cap and bounded memory. |
| `include/asio_full_mcp/host_validation.hpp`, `src/host_validation.hpp/.cpp` | DNS-rebinding protection: `HostValidation` (on/off + allowed hosts, in `McpServerState`), `check_host_and_origin()` (run first for every HTTP request by `run_http_protocol_loop()`), `host_of_authority()`/`host_of_origin()` parsing, `resolve_host_validation()` (ServerOptions + environment, used by `run_server()`), the bounded rejection log. See [Security](security.md#security-dns-rebinding-protection). |
| `src/trusted_proxy.hpp` | `trust_proxy()`, `client_key()`, `client_used_https()`, `client_host()`: believe proxy headers only with `MCP_TRUST_PROXY=1` and a loopback peer. |
| `include/asio_full_mcp/testing/*`, `tests/support/*.cpp` | `asio_full_mcp::testing`: test framework, test runner `main()` and helpers for plugin tests, see [Testing](testing.md#testing). |
| `examples/example_server/main.cpp`, `examples/example_server/plugins/*` | The example server: its own `main()` and the demo plugins, see [Bundled plugins](extending.md#bundled-plugins). |

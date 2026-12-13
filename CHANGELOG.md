<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
Before 1.0.0, a minor version (0.x) may change the API without
compatibility shims.

## [Unreleased]

### Added

- **Configurable grace period:** `ServerOptions::shutdown_grace`
  (`std::optional<std::chrono::milliseconds>`) and the environment variable
  `MCP_SHUTDOWN_GRACE_MS` set the graceful-termination budget that the
  `on_shutdown` hook and the connection drain share (previously a fixed
  5 s). The option wins over the variable; the default stays 5 s. A
  negative option value makes `run_server()` return 1.
- **Application WebSocket endpoints:** `state.websocket_routes.register_route({.path, .handler, .options})`
  (`asio_full_mcp/websocket_routes.hpp`) serves WebSocket endpoints besides MCP
  over WebSocket, e.g. for live dashboards and device control panels.
  Handler callbacks `authorize` (refuse with any HTTP response before the
  upgrade), `on_open`, `on_message` (awaited, one at a time, in order) and
  `on_close` (exactly once). `WebSocketConnection` has thread-safe
  `send_text()`/`send_binary()` with a per-connection queue cap (overflow
  closes with 1008), `async_wait_drained()`, `close()`, the upgrade request,
  peer, TLS flag, path, query and `user_data`. Per-route options: message size limit (1009), queue cap,
  handshake/idle timeouts with keep-alive pings, same-origin check (403,
  on by default) and connection limit (503). At shutdown open connections
  get close 1001 at once. Upgrades of unregistered paths go to the MCP
  WebSocket transport as before. New example plugin `ws_echo` with
  `examples/example_server/www/ws-echo.html`. See docs/extending.md,
  "WebSocket endpoints".
- `ShutdownCoordinator::register_session()` takes an optional
  `on_shutdown_start` callback, run on the connection's executor when
  `initiate_shutdown()` is called.
- **Cookies:** `cookie_value(req, name)` and `set_cookie(res, name, value,
  CookieOptions{max_age, path, http_only, secure, same_site})` in
  `asio_full_mcp/cookies.hpp`. Strict defaults (`HttpOnly`,
  `SameSite=Strict`, `Path=/`); one `Set-Cookie` header per call; names,
  values and attributes with characters that could inject headers (CR/LF,
  `;`, ...) throw `std::invalid_argument`. See docs/extending.md, "An HTTP
  page".
- **Lifecycle hooks:** `ServerOptions::on_started(state, executor)` (after
  the listener is bound, before the worker threads run: start timers and
  coroutines there) and `ServerOptions::on_shutdown(state) ->
  awaitable<void>` (on SIGINT/SIGTERM, after accepting stopped and before
  the connection drain, within the existing grace period). See
  docs/building.md, "Lifecycle hooks".
- **Tools on and off at runtime:** `register_tool()` now returns a
  `ToolHandle` (`name()`, `enabled()`, `enable()`, `disable()`, `remove()`)
  that switches the tool for the whole server, from any thread. A disabled
  tool is missing from `tools/list` and `tools/call` answers `-32602 Unknown
  tool`, like a name never registered; calls already running finish. Each
  real change sends one `notifications/tools/list_changed`, no-ops send
  none. Code that ignores the return value compiles unchanged. New example
  plugin `feature_switch` (with `FEATURE_SWITCH_DEMO=1`). See
  docs/extending.md, "Enabling, disabling and removing tools at runtime".
- **Tool-call middleware (opt-in):** `state.tools.add_middleware(
  [](ToolCallInfo call, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {...})`
  wraps every tool call (first added = outermost). It runs after the
  `inputSchema` validation, can change the arguments or the result, or answer
  without calling the tool. Without middleware nothing changes. New example
  plugin `call_log` (with `CALL_LOG=1`: logs each tool call's name and
  duration to stderr). See docs/extending.md, "Tool-call middleware".
- **Static files from a folder on disk (opt-in):** `MCP_STATIC_DIR=<folder>`
  (mounted at `MCP_STATIC_PREFIX`, default `/` as a catch-all) or
  `asio_full_mcp::register_static_dir(state.http_routes, "/assets/*", folder,
  options)` from a plugin, several folders at different prefixes. Exact routes,
  longer prefixes, `/mcp` and the OAuth/well-known endpoints still win.
  Traversal, dotfiles, encoded separators, NUL, drive letters and symlinks out
  of the folder are refused (canonical path must stay below the folder);
  GET/HEAD only, `index.html` for directories, no listings, content type by
  extension with `nosniff`, weak ETag + `Last-Modified` with `304`,
  configurable `Cache-Control`, small in-memory cache, size cap
  (`MCP_STATIC_MAX_AGE`, `MCP_STATIC_MAX_FILE_BYTES`, `MCP_STATIC_CACHE_BYTES`).
  The example server has a tiny `www/` folder. See docs/static-files.md.

### Changed

- `ToolRegistry::find_tool()` returns `std::shared_ptr<const ToolDefinition>`
  (was `const ToolDefinition*`), so a tool removed during a call stays alive
  until the call ends; `auto t = state.tools.find_tool(...)` works with both.
  `ToolRegistry` is now thread-safe (the resource and prompt registries are
  not).

### Fixed

- `HEAD` requests to plugin routes no longer get the GET body written after
  the headers (the transport now sends the headers, including
  `Content-Length`, without the body).

## [0.2.0] - 2026-12-11

### Added

- **Tests:** `MCP_TEST_FILTER=<text>` runs only the test cases whose name
  contains the text; `MCP_TEST_TRACE=1` prints each case's name to stderr
  before it runs and its duration after it (CI sets it, so a crash names
  its test).
- **Typed tool arguments (opt-in):** `asio_full_mcp/typed_args.hpp`.
  Describe a struct with `ASIO_FULL_MCP_ARGS(Args, (member, "description"), ...)`
  (or `BOOST_DESCRIBE_STRUCT`), then use `.input_schema =
  asio_full_mcp::schema_of<Args>()` and `.handler =
  asio_full_mcp::typed_handler<Args>(...)` in an ordinary `register_tool({...})`
  block: the schema is generated from the struct and the handler gets the
  parsed struct. Arguments that don't fit answer `Invalid arguments: '<field>'
  ...` (isError) without calling the handler. The `multiply` example tool uses
  it (its `tools/list` entry is unchanged).
- **Schema builder:** `asio_full_mcp/schema.hpp`, e.g.
  `schema::object({schema::field("a", schema::number().description("First operand"))})`
  for hand-written inputSchemas.
- **Tests:** the "Try the demo" sign-in limits: the global demo cap per
  minute (`MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE`), and the demo button's own
  per-client limiter, which does not draw on the global credential sign-in
  budget.
- **HTTP prefix routes and query parameters:** a route path ending in `/*`
  (e.g. `/api/*`) serves the prefix and everything below it (exact routes
  win, then the longest prefix; `/*` is a catch-all that never gets `/mcp`
  or the core routes). `HttpRouteRequest` gains `path`, `subpath` (both raw)
  and `query` (`QueryParams`, percent-decoded); new
  `HttpRouteRegistry::match()`. Existing handlers compile unchanged.
  Example: `echo_page` plugin (`/echo/*`).

### Changed

- **Package version 0.2:** the CMake package uses `SameMinorVersion`
  compatibility, so consumers update `find_package(asio-full-mcp 0.1 ...)` to
  `0.2` (and the FetchContent tag to `v0.2.0`).
- **Documentation split into docs/:** the README is a short front page
  (quick start, minimal library example, what is supported); building,
  configuration, extending, protocol notes, security, architecture and
  testing moved unchanged into one file each under `docs/`.

### Fixed

- **Shutdown closing a connection from the wrong thread:** the close
  callbacks of `ShutdownCoordinator::force_close_remaining()` ran on the
  calling thread (`run_server()`'s drain timer outside the connection's
  strand, or the test servers' main thread) and closed a socket that the
  connection's coroutine was using at the same moment. Asio sockets are not
  thread-safe; this crashed intermittently (SIGSEGV in
  `epoll_reactor::cancel_ops`). `register_session()` (and `SessionScope`)
  take the connection's executor; the close runs there, and is skipped if
  the connection has unregistered in the meantime.
- **Tests:** "Subscriptions/HTTP: invalid filter, legacy request,
  server-wide cap" waited for the 120 s idle timeout (it read until `}}`,
  but the error body ends with `"jsonrpc":"2.0"}`).

## [0.1.0] - 2026-12-10

First public release.

### Added

- **Protocol revisions side by side:** session-based MCP 2025-11-25 (also
  negotiates 2025-06-18, 2025-03-26 and 2024-11-05) and the stateless
  revision 2026-07-28 (no `initialize`, per-request `_meta` with protocol
  version and client capabilities, `server/discover`,
  `subscriptions/listen`), chosen per request on the same endpoint;
  `MCP-Protocol-Version` header checks.
- **Transports:** stdio, Streamable HTTP (HTTP or HTTPS with `--cert`/`--key`,
  Server-Sent Events, sessionless requests for 2026-07-28) and WebSocket
  (`ws://` / `wss://`), sharing one dispatcher; graceful shutdown on
  SIGINT/SIGTERM.
- **Server features:** tools (JSON Schema argument validation, annotations,
  required client capabilities), resources and `{var}` URI templates,
  prompts, `completion/complete`, progress notifications, logging to the
  client (`logging/setLevel` for 2025-11-25, `_meta` log level for
  2026-07-28), `list_changed` notifications and resource subscriptions
  (`resources/subscribe` for 2025-11-25, `subscriptions/listen` for
  2026-07-28, ended with `notifications/cancelled`), server identity
  (`serverInfo` with title, website and icons), plugin HTTP pages,
  local-only usage statistics (`/stats`).
- **Questions to the client:** one API (`ctx.elicit()`, `ctx.sample()`,
  `ctx.list_roots()`, `ctx.ask()`) that sends elicitation, sampling and
  roots requests mid-call to 2025-11-25 sessions and answers 2026-07-28
  requests with multi round-trip `InputRequiredResult`s (sealed, bound
  `requestState`).
- **OAuth 2.1:** authorization server in the core for a plugin's own
  sign-in (`enable_oauth_server()` with an `OAuthProvider`: metadata
  (RFC 8414), dynamic client registration (RFC 7591), Client ID Metadata
  Documents (URL `client_id`s, SSRF-safe fetch), PKCE S256, one-time codes,
  refresh tokens, optional demo sign-in), stateless sealed tokens
  (AES-256-GCM, `MCP_OAUTH_TOKEN_KEY`); resource-server checks on `/mcp`
  and WebSocket upgrades with protected resource metadata (RFC 9728) and
  `WWW-Authenticate` challenges, also usable with an external token check
  (`enable_mcp_auth()`).
- **Security:** Host/Origin allowlist against DNS rebinding (on by default,
  `MCP_ALLOWED_HOSTS`), rate limits for new sessions, sessionless requests,
  client registrations and sign-ins (per client and global), session cap,
  trusted local proxy support (`MCP_TRUST_PROXY`).
- **Plugins:** self-registering plugins (`REGISTER_MCP_PLUGIN`, disable by
  name with `MCP_DISABLED_PLUGINS`), the application's own `main()` with
  `run_server()` / `ServerOptions`, and the CMake helpers
  `asio_full_mcp_add_plugin()`, `asio_full_mcp_add_server()` and
  `asio_full_mcp_add_test()`.
- **Package:** installable CMake package `asio-full-mcp`
  (`find_package(asio-full-mcp 0.1)`, targets `asio_full_mcp::core` and
  `asio_full_mcp::testing`) or `FetchContent`; generated
  `asio_full_mcp/version.hpp`. Template project in `examples/standalone`.
- **Testing support (`asio_full_mcp::testing`):** a small test framework
  with its own `main()`, `make_server()` / `dispatch()`, a loopback HTTP
  server with a fake OAuth sign-in (`asio_full_mcp::testing::oauth`),
  `make_access_token()` / `access_token_subject()` for plugins with their
  own sign-in, and portable `set_env()` / `unset_env()`.
- **Conformance:** the official MCP conformance suite runs in CI against
  `mcp_conformance_server`: 30/30 scenarios for 2025-11-25 (suite 0.1.16)
  and 37/37 for 2026-07-28 (0.2.0-alpha.12; the tasks extension is not
  implemented).
- **Platforms:** CI on Linux (GCC, plus AddressSanitizer and
  UndefinedBehaviorSanitizer), macOS (Apple Clang) and Windows (MSVC).

[Unreleased]: https://github.com/nettomation/asio-full-mcp/compare/v0.2.0...HEAD
[0.2.0]: https://github.com/nettomation/asio-full-mcp/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/nettomation/asio-full-mcp/releases/tag/v0.1.0

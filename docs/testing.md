<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Testing and conformance

## Testing

`asio_full_mcp::testing` is the library's test support, installed and
exported with the package so applications test their plugins with it
(public API only; [`examples/standalone`](../examples/standalone/README.md)
does, against the installed package):

- `asio_full_mcp/testing/test_framework.hpp`: a tiny self-registering
  framework (no external dependency): `TEST_CASE("...") { ... }` with
  `REQUIRE` / `REQUIRE_FALSE` / `REQUIRE_EQ`;
- the test runner's `main()` (`tests/support/test_main.cpp`, in the
  library): a test binary consists of `TEST_CASE`s only and exits non-zero
  when one fails. `MCP_TEST_FILTER=<text>` runs only the cases whose
  name contains the text; `MCP_TEST_TRACE=1` writes `[RUN ] <name>` to
  stderr (unbuffered) before each case and its duration after it, so a
  crash log names the case that crashed (CI sets it: the `[PASS]` lines go
  to buffered stdout and are lost when the process dies);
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
[`expected-failures-2025-11-25.yml`](../examples/conformance_server/expected-failures-2025-11-25.yml)
and
[`expected-failures-2026-07-28.yml`](../examples/conformance_server/expected-failures-2026-07-28.yml).
The CI job `conformance` passes these files to the suite
(`--expected-failures`): it fails on any failure not listed (a regression)
and on a listed entry that passes now, so a change that fixes a scenario
removes its entry in the same pull request. A WARNING counts as a failure
there.

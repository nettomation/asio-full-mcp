<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Protocol notes

## Protocol versions (`protocol_version.hpp`)

Supported MCP revisions: `2025-11-25`, `2025-06-18`, `2025-03-26`,
`2024-11-05`. `initialize` answers with the revision the client asked for
if it is one of these, otherwise with the newest. Over HTTP, requests after
`initialize` may carry `MCP-Protocol-Version`; an unsupported value gets
`400` with an `UnsupportedProtocolVersionError` body (below), a missing
header means `2025-03-26`. Newer revisions only add
optional features, so one implementation serves them all.

## Revision 2026-07-28 (`request_context.hpp`, `request_context_parse.hpp`, `http_request_metadata.hpp`), in progress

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
(multi round-trip requests, see [Asking the user](extending.md#asking-the-user-elicitation)).
Log messages follow the request's `logLevel` (see
[Logging](extending.md#logging-log-messages-to-the-client)).
Change notifications are opt-in through `subscriptions/listen` (see
[Change notifications](extending.md#change-notifications-list_changed-and-resource-updates)).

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

## HTTP: both revisions on one endpoint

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
  [required client capability](extending.md#required-client-capabilities): `400` with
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

## Server identity (serverInfo) and icon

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
`asio_full_mcp/version.hpp`: `ASIO_FULL_MCP_VERSION` (`"0.2.0"`, the CMake
project version), `ASIO_FULL_MCP_VERSION_MAJOR/_MINOR/_PATCH` and
`asio_full_mcp::library_version()`. The outbound User-Agents
(`https_client.hpp` default `asio-full-mcp/1.0`, CIMD fetches
`asio-full-mcp-oauth/1.0`) identify the library and are not tied to the
server identity.

An icon goes into `ServerIdentity::icons` as `data:` URIs (standard
base64), so it works on every transport without a public URL; a plugin can
also serve the files, e.g. at `/icon.svg` and `/favicon.ico`, with
`static_content_route()` (`http_routes.hpp`).

## Session lifecycle (HTTP, session tracking on)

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

## WebSocket

`/mcp` accepts `Upgrade: websocket` on the plain and the TLS listener.
`run_http_protocol_loop()` admits it like an `initialize`, then hands the
stream to `ws_transport.cpp`. Each text frame is one JSON-RPC message;
responses, progress and change notifications come back as text frames.

## Transport differences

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

## Graceful shutdown

On `SIGINT`/`SIGTERM` the acceptor closes, open connections get up to 5
seconds to finish, then whatever is still open is force-closed and
`run_server()` returns 0.

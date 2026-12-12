<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Extending: plugins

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

## A tool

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

### Typed arguments

Instead of reading `args` as JSON, a tool can take its arguments as a C++
struct (opt-in; `#include "asio_full_mcp/typed_args.hpp"`). Describe the
members once with `ASIO_FULL_MCP_ARGS` next to the struct (same namespace,
namespace scope), then generate the schema with `schema_of<T>()` and wrap the
handler with `typed_handler<T>()`, inside the usual `register_tool({...})`
block. From `examples/example_server/plugins/multiply_tool_plugin.cpp`:

<!-- snippet: examples/example_server/plugins/multiply_tool_plugin.cpp -->
```cpp
struct MultiplyArgs {
    double a = 0;
    double b = 0;
};
ASIO_FULL_MCP_ARGS(MultiplyArgs, (a, "First operand"), (b, "Second operand"))

void register_multiply_tool(McpServerState& state) {
    state.tools.register_tool({
        .name = "multiply",
        .description = "Multiplies two numbers immediately",
        .input_schema = asio_full_mcp::schema_of<MultiplyArgs>(),
        .handler = asio_full_mcp::typed_handler<MultiplyArgs>(
            [](const MultiplyArgs& args, const ToolContext&) -> net::awaitable<json> {
                co_return ToolRegistry::make_text_result(std::to_string(args.a * args.b));
            }),
```

The generated schema is the one you would write by hand
(`{"type":"object","properties":{"a":{"type":"number","description":"First operand"},...},"required":["a","b"]}`).

- **Member types:** `bool` (boolean), integers (integer; unsigned ones get
  `"minimum": 0`), floating point (number), `std::string`,
  `std::optional<T>`, `std::vector<T>` (array) and nested structs described
  the same way (object). Every member is required except `std::optional`
  ones, which stay empty when the argument is absent or `null`.
- **Constraints:** an entry may carry a third element, a schema whose keys
  are added to the generated one:
  `(steps, "Number of steps", asio_full_mcp::schema::integer().minimum(1).maximum(20))`.
  An empty description (`(x, "")`) is left out.
- **Boost.Describe:** a struct described with `BOOST_DESCRIBE_STRUCT`
  (public members) works too, without descriptions.
- **Errors:** the dispatcher checks the arguments against the schema first;
  `typed_handler` then parses them into the struct and catches what the
  schema check does not (array elements, the C++ type's integer range, a
  hand-written schema that does not match the struct). Either way the model
  gets the same kind of answer, a tool result with `isError: true` and
  e.g. `Invalid arguments: 'weights[1]' must be a number.`, and the handler
  is not called. Arguments that are not members are ignored (like the schema
  check, which accepts extra arguments).
- The handler may also take only `(const Args&)`. Streaming tools work the
  same way (`ctx.report_progress(...)`).

For hand-written schemas there is a small builder in
`asio_full_mcp/schema.hpp` (every field required unless `.optional()`):

```cpp
namespace schema = asio_full_mcp::schema;
.input_schema = schema::object({
    schema::field("a", schema::number().description("First operand")),
    schema::field("unit", schema::string().enum_({"C", "F"}).default_("C")).optional(),
}),
```

Builders: `number()`, `integer()`, `string()`, `boolean()`, `array(items)`,
`object(fields)`; modifiers: `description()`, `enum_()`, `minimum()`,
`maximum()`, `default_()`. The result converts to `json`, so it also fits
`ctx.elicit(message, schema)`.

### Required client capabilities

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

### Enabling, disabling and removing tools at runtime

`register_tool()` returns a `ToolHandle`. Keep it when a tool should come
and go while the server runs (a feature switch, maintenance, a plugin whose
backend went away); ignoring it is fine otherwise. From
`examples/example_server/plugins/feature_switch_plugin.cpp` (active with
`FEATURE_SWITCH_DEMO=1`):

<!-- snippet: examples/example_server/plugins/feature_switch_plugin.cpp -->
```cpp
    ToolHandle beta = state.tools.register_tool({
        .name = "beta_report",
        .description = "A feature that can be switched off at runtime",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("Beta report: all good.");
        }
    });
```

and later, e.g. from another tool's handler or a timer:

```cpp
beta.disable();  // gone from tools/list; tools/call answers like an unknown tool
beta.enable();   // back, at its old place in tools/list
beta.remove();   // unregistered; the name can be registered again
```

- **Server-wide:** every client sees the same tool set. There is no
  per-session or per-user visibility; a tool only some users may run stays
  enabled and answers the others with an error result
  (`ToolRegistry::make_text_result("...", true)`).
- **Disabled** tools are missing from `tools/list`, and `tools/call` gets
  the same error as a name that was never registered: JSON-RPC `-32602`,
  `Unknown tool: <name>`.
- **Notifications:** each change of the visible tool set sends one
  `notifications/tools/list_changed` to every client listening for it (the
  session's `GET /mcp` stream, stdio and WebSocket connections, 2026-07-28
  `subscriptions/listen` streams with `toolsListChanged`); the server always
  advertises `tools.listChanged`. Calls that change nothing (`disable()` on
  a disabled tool, `remove()` of a disabled tool) send nothing.
- **Return values:** `enable()`, `disable()` and `remove()` return `true`
  when they changed something. `enabled()` tells whether the tool is
  registered and enabled. A handle whose tool was removed, or replaced by a
  new `register_tool()` with the same name (that one has its own handle),
  or whose server is gone, does nothing and returns `false`.
- **Threads:** the handle and `register_tool()`/`remove_tool()` are
  thread-safe; call them from any thread. `tools/list` and each tool lookup
  see one consistent state. A call that is already running when its tool is
  disabled or removed finishes normally; only new calls are refused.
- **Statistics** (`/stats`) keep the counts of a removed tool under its name.
- The handle is a small copyable value (a weak reference): it never keeps
  the server alive.

## Tool-call middleware

Behaviour that every tool should share (logging, timing, counting, access
checks) can wrap all tool calls instead of being repeated in each handler.
Tools stay ordinary `register_tool({...})` blocks; a plugin function adds a
middleware with `state.tools.add_middleware(...)`. It gets the call (tool
name via `call.name()`, definition and annotations via `call.tool`,
arguments in `call.arguments`), the tool's `ctx`, and `next`, the rest of
the chain. From `examples/example_server/plugins/call_log_plugin.cpp`
(active with `CALL_LOG=1`):

<!-- snippet: examples/example_server/plugins/call_log_plugin.cpp -->
```cpp
    state.tools.add_middleware(
        [](ToolCallInfo call, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
            const std::string name = call.name();
            const auto start = std::chrono::steady_clock::now();
            json result = co_await next(std::move(call), ctx);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            std::cerr << "[call_log] " << name << " " << ms << " ms"
                      << (result.is_object() && result.value("isError", false) ? " (error)" : "") << "\n";
            co_return result;
        });
```

Rules:

- **Order:** middleware runs in the order it was added; the first added is
  the outermost (its code before `next` runs first, after `next` last).
- **Opt-in:** without middleware the handler is called directly; responses
  and `tools/list` are unchanged.
- **Validation first:** unknown tools, missing required client capabilities
  and arguments that fail the `inputSchema` are answered before any
  middleware runs. A middleware may change `call.arguments` before passing
  the call on; changed arguments are **not** validated again.
- **Short-circuit:** return a result without calling `next` (e.g.
  `ToolRegistry::make_text_result("Not allowed", true)`) and the tool does
  not run.
- **Errors:** an exception from a middleware is answered like one from the
  tool (a JSON-RPC error, e.g. `-32603 Internal error`).
- **Statistics** count the result the whole chain returns.
- **Progress and log messages** go through `ctx` unchanged; the code after
  `next` runs once the tool has returned its final result.
- **Questions (elicitation):** in 2025-11-25 sessions the question is asked
  inside `next`. In 2026-07-28 (multi round-trip requests) the first call
  returns, the library replaces the chain's result with the questions, and
  every retry of the client is a new call through the whole chain.
- **Who is calling:** `ctx.request()` (protocol revision, client info and
  capabilities), `ctx.session_id()`, `ctx.bearer_token()`.
- **When:** add middleware at startup (from a plugin function); after the
  first tool call `add_middleware()` throws `std::logic_error`.

## A resource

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

## A prompt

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

## An HTTP page

Besides `/mcp`, a plugin can serve plain HTTP pages (a front page at `/`,
documentation; the core's OAuth sign-in pages work this way). The handler gets the request, the TCP peer address and
whether this hop is TLS, and returns the complete response. Paths are
matched without the query string; `/mcp` is reserved; unknown paths get a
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

**Prefix routes and query parameters.** A path ending in `/*` is a prefix
route: `/api/*` serves `/api`, `/api/` and everything below `/api/`. Rules:

- an exact route wins over a prefix route (`/api/status` next to `/api/*`);
- among prefix routes the longest prefix wins (`/api/v2/*` over `/api/*`);
- `/*` is a catch-all for whatever nothing else serves; it never gets
  `/mcp`, and the core routes (OAuth, `/.well-known/...`) are exact, so they
  still win;
- `*` is allowed only as the last segment; `/mcp/*` is rejected.

Besides `req`, `peer` and `tls` the handler gets:

| Field | Meaning |
|---|---|
| `r.path` | request path without the query string, raw (not percent-decoded) |
| `r.subpath` | for a prefix route the raw rest after the prefix (`x/y` for `/api/x/y`, empty for `/api` and `/api/`); empty for exact routes. Not decoded and may contain `..`: check it before using it as a file name |
| `r.query` | `QueryParams`, parsed once per request: `get(name)` (first value, `std::optional`), `all(name)`, `contains(name)`, `items()`. Values are percent-decoded, `+` is a space, `?flag` has an empty value, a malformed escape (`%zz`) is kept literally |

**Cookies.** `asio_full_mcp/cookies.hpp`: `cookie_value(r.req, "sid")`
returns the value of a cookie from the request's `Cookie` header(s)
(`std::optional`; several headers and pairs, whitespace and double quotes
handled, the first occurrence wins). `set_cookie(res, "sid", value,
CookieOptions{...})` appends one `Set-Cookie` header per call. Defaults:
`Path=/`, `HttpOnly`, `SameSite=Strict`, session cookie; set `.secure = true`
on HTTPS and `.max_age` for a persistent one (`0s` deletes). Names must be
tokens and values RFC 6265 cookie-octets (no space, `"`, `,`, `;`, `\`,
control characters such as CR/LF, non-ASCII): anything else throws
`std::invalid_argument`, so no header can be injected through them; encode
other data first (e.g. base64url). `SameSite=None` requires `secure`.
Form posts (`application/x-www-form-urlencoded`) parse with
`QueryParams(r.req.body())`.

**Files from a folder.** `asio_full_mcp::register_static_dir(state.http_routes,
"/assets/*", folder)` (`asio_full_mcp/static_files.hpp`) serves a folder on disk
through a prefix route, with the path checks, content types and caching
headers done for you; see [Static files](static-files.md).

`examples/example_server/plugins/echo_page_plugin.cpp` registers `/echo/*`:
`curl 'http://127.0.0.1:8080/echo/a/b?name=Jane+Doe'` answers with the
subpath `a/b` and `Hello, Jane Doe!`, both HTML-escaped (they come from the
client).

## WebSocket endpoints

Besides MCP over WebSocket (an upgrade of `/mcp`), a plugin can serve its own
WebSocket endpoints, e.g. for live dashboards or device control panels in a
browser (`asio_full_mcp/websocket_routes.hpp`). The example plugin
`ws_echo` answers every text message:

<!-- snippet: examples/example_server/plugins/ws_echo_plugin.cpp -->
```cpp
void register_ws_echo(McpServerState& state) {
    state.websocket_routes.register_route({
        .path = "/ws/echo",
        .handler = {
            .on_message = [](const WebSocketConnectionPtr& conn, std::string message,
                             bool is_text) -> net::awaitable<void> {
                if (is_text) conn->send_text("echo: " + message);
                co_return;
            },
        },
        .options = {.max_message_bytes = 4096},
    });
}
```

`examples/example_server/www/ws-echo.html` is a page using it: run the
example server with `MCP_STATIC_DIR=examples/example_server/www` and open
`http://127.0.0.1:8080/ws-echo.html`.

**Routing.** An upgrade request whose path (without the query string) equals
a registered path goes to that route; paths are exact, `/mcp` is reserved.
Upgrades of every other path keep going to the MCP WebSocket transport as
before (with its bearer-token check and session limits). The Host/Origin
allowlist ([DNS-rebinding protection](security.md#security-dns-rebinding-protection))
applies to app routes too; `MCP_DISABLE_WEBSOCKET` switches off only the MCP
WebSocket transport. Plain and TLS listeners both work.

**Before the handshake**, in this order: the same-origin check (403), the
route's connection limit (503), then the handler's optional `authorize`
(return a response such as 401/403 to refuse; the connection is closed and
never upgraded). The MCP bearer token is not checked for app routes:
authenticate in `authorize` (a cookie, a query token).

**Handler** (`WebSocketHandler`, every member optional):

| Callback | When |
|---|---|
| `authorize(const HttpRouteRequest&) -> awaitable<optional<HttpResponse>>` | before the handshake; `nullopt` accepts |
| `on_open(conn)` | after the handshake, before the first message |
| `on_message(conn, message, is_text) -> awaitable<void>` | one complete message; messages of a connection are delivered one at a time, in order: the next is read when the awaitable completes. Sends only queue and never wait, so a handler that sends cannot stall the connection; one that awaits the client (e.g. `async_wait_drained()` while the client writes without reading) pauses reading until the idle timeout drops the connection. An exception closes with 1011 |
| `on_close(conn, ec)` | exactly once per opened connection, after the last `on_message`: `websocket::error::closed` after a close handshake (either side), `net::error::operation_aborted` at server shutdown, otherwise the transport error |

The callbacks run on the connection's strand (`conn->executor()`).

**Connection** (`WebSocketConnectionPtr`, keep it as long as you like):
`send_text()`/`send_binary()` are thread-safe and non-blocking from any
thread; they queue the message (written in order, one at a time) and return
`false` when the connection is closing or closed. `close(code, reason)`
writes what is queued, then the close frame (idempotent). Also `id()`,
`is_open()`, `peer()`, `tls()`, `path()`, `query()`, `upgrade_request()`
(headers, cookies), `queued_bytes()`, `async_wait_drained(below)` (completes
when at most `below` bytes are queued; throws once the connection ended) and
`user_data` (a `shared_ptr<void>` for your own per-connection data; set it in
`on_open`).

**Recommended pattern for live pages: client-driven pull.** The page sends a
request ("changes since version 41"); the server answers once, as soon as
something newer exists (at once if it already does), and the page sends the
next request after it has handled the answer. With one outstanding request
per client a slow client gets fewer, aggregated updates instead of a growing
queue, and a reconnecting page simply asks with its last version. In
`on_message`, `co_await` until your data's version passes the one requested
(e.g. a timer or channel your data source signals), then `send_text()` the
answer; messages of one connection are handled one at a time, so the next
request is read only after that. If an application really wants to push to
everyone, a broadcast set is a few lines: a mutex-protected
`std::map<std::uint64_t, WebSocketConnectionPtr>` filled in `on_open`,
emptied in `on_close`, and a loop calling `send_text()` (which never blocks;
the per-connection queue cap protects the server from clients that stop
reading).

**Options** (`WebSocketOptions`, per route):

| Option | Default | Meaning |
|---|---|---|
| `max_message_bytes` | 1 MiB | a bigger incoming message closes the connection with 1009 |
| `max_queued_bytes` | 8 MiB | outgoing bytes not yet written; a send beyond it returns `false` and closes with 1008, so a client that stops reading cannot grow server memory |
| `handshake_timeout` | 10 s | upgrade and close handshake limit |
| `idle_timeout` | 60 s | nothing received (not even a pong) for this long drops the connection; 0 = none |
| `keep_alive_pings` | true | with an idle limit, ping at half of it so quiet but healthy clients stay |
| `require_same_origin` | true | an `Origin` header that does not name the request's `Host` gets 403 ([why](security.md#application-websockets)) |
| `max_connections` | 64 | open connections of this route; more get 503. 0 = no limit |

**Shutdown.** At SIGINT/SIGTERM every open app WebSocket gets close 1001
("going away") right away, on its own strand; the drain waits for the close
handshakes, and connections still open at the end of the grace period are
closed hard, as all others.

## Protecting /mcp with OAuth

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

## Adding sign-in (OAuth) to a plugin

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

## Streaming tool calls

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

## Logging (log messages to the client)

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

## Asking the user (elicitation)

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

## Change notifications (list_changed and resource updates)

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

The tool registry is thread-safe: tools can be registered, removed,
enabled and disabled from any thread at any time (see "Enabling, disabling
and removing tools at runtime"). The resource and prompt registries are
**not thread-safe**. Plugins register at startup, before any worker thread
runs, which is safe. Changing them later is only safe with `--threads 1`;
with more threads, add locking to those registries first.

## Bundled plugins

The plugin name (for `MCP_DISABLED_PLUGINS`) is the string given to
`REGISTER_MCP_PLUGIN`; it must match exactly. Names that match no plugin are
ignored.

| File | Plugin name | Registers |
|---|---|---|
| `examples/example_server/plugins/multiply_tool_plugin.cpp` | `multiply` | `multiply` tool (smallest example; typed arguments) |
| `examples/example_server/plugins/slow_countdown_tool_plugin.cpp` | `slow_countdown` | `slow_countdown` tool (progress streaming) |
| `examples/example_server/plugins/greet_me_tool_plugin.cpp` | `greet_me` | `greet_me` tool (asks the user for their name: elicitation) |
| `examples/example_server/plugins/feature_switch_plugin.cpp` | `feature_switch` | Only with `FEATURE_SWITCH_DEMO=1`: `beta_report` tool and `set_beta_report` tool that switches it off and on (`ToolHandle`) |
| `examples/example_server/plugins/echo_page_plugin.cpp` | `echo_page` | HTTP prefix route `/echo/*`: shows the subpath and the `name` query parameter |
| `examples/example_server/plugins/ws_echo_plugin.cpp` | `ws_echo` | WebSocket endpoint `/ws/echo`: answers each text message (request/response) |
| `examples/example_server/plugins/oauth_demo_plugin.cpp` | `oauth_demo` | Only with `MCP_EXAMPLE_OAUTH_PASSWORD`: sign-in (OAuth) with a demo login, `whoami` tool; protects `/mcp` |
| `examples/example_server/plugins/server_resources_plugin.cpp` | `server_resources` | `config://server/settings`, `status://system/uptime` |
| `examples/example_server/plugins/service_logs_plugin.cpp` | `service_logs` | `logs://service/{service_name}` template + `diagnose_service` prompt |
| `examples/conformance_server/plugins/conformance_plugin.cpp` | `conformance` | Only in `mcp_conformance_server`: the official conformance suite's `test_*` tools, `test://` resources and template, `test_*` prompts ([Conformance](testing.md#conformance-official-mcp-test-suite)) |

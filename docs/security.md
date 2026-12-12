<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Security and authentication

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

## Application WebSockets

Browsers let any web page open a WebSocket to any site, with that site's
cookies attached (WebSockets are not covered by CORS). An endpoint that
trusts a session cookie would therefore accept commands from a foreign page
the user happens to visit (cross-site WebSocket hijacking). App routes
(`state.websocket_routes`, [WebSocket endpoints](extending.md#websocket-endpoints))
defend against it in two layers:

- the Host/Origin allowlist above, as for every request;
- `WebSocketOptions::require_same_origin` (on by default): an `Origin`
  header must name exactly the `Host` the request was sent to (scheme
  default ports ignored), otherwise 403 before the handshake. Browsers
  always send `Origin` on WebSocket upgrades; requests without it (native
  clients, scripts) pass, so it is no authentication. Turn it off only for
  an endpoint that is meant for pages on other origins and authenticates
  without cookies.

App routes do not use the MCP bearer token. Authenticate in the handler's
`authorize` callback, which sees the upgrade request (cookies, query
parameters, the peer address) and refuses with any response (401, 403)
before the connection is upgraded. Limits per route: message size, queued
outgoing bytes, idle timeout and number of connections.

## Authentication: OAuth 2.1

A plugin that turns on the core's authorization server
([Adding sign-in (OAuth) to a plugin](extending.md#adding-sign-in-oauth-to-a-plugin))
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

## Static files from disk

A folder served with `MCP_STATIC_DIR` or `register_static_dir()` is public:
everyone who can reach the server can read every file in it (DNS-rebinding
protection still applies, OAuth does not). Put only files meant for the web
there. The server refuses with `404`:

- `..`, `.` and every other path segment starting with `.` (`.git`, `.env`,
  `.well-known`), also when percent-encoded (`%2e%2e/`, `..%2f`);
- NUL and control characters, `\` (also `%5c`), `:` (drive letters, NTFS
  alternate data streams) and absolute paths (`%2Fetc/passwd`);
- a path whose canonical form (`std::filesystem::weakly_canonical`, which
  resolves symlinks) is not below the canonical folder: a symlink inside the
  folder that points outside it is not followed (there is no option to
  allow it), one pointing to another file inside the folder works;
- anything but a regular file; a directory serves its `index.html`, never a
  listing.

Details in [Static files](static-files.md#security-model).

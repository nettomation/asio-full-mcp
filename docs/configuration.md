<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Running and configuration

## Running

Both servers take the same flags (parsed by `parse_server_options()`, see
[Your own main()](building.md#your-own-main-and-serveroptions)). Settings beyond the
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
| `MCP_SHUTDOWN_GRACE_MS` | `5000` | Grace period of the graceful termination on SIGINT/SIGTERM, in milliseconds (whole number >= 0): covers the `on_shutdown` hook and the drain of open connections together; what is still open then is force-closed. A value set in `ServerOptions::shutdown_grace` wins over this. See [Lifecycle hooks](building.md#lifecycle-hooks-on_started-and-on_shutdown). |
| `MCP_STATS_LOG_MINUTES` | `60` | Interval of the `stats {...}` line in the server log (the record that survives restarts); `0` = off. |
| `MCP_INIT_MAX_PER_MINUTE` | `30` | New sessions (`initialize`, WebSocket upgrades) per client IP per minute; `429` beyond. |
| `MCP_STATELESS_MAX_PER_MINUTE` | `600` | Sessionless (2026-07-28) HTTP requests per client IP per minute; `429` beyond. |
| `MCP_STATELESS_GLOBAL_PER_MINUTE` | `6000` | Sessionless (2026-07-28) HTTP requests from all clients per minute. |
| `MCP_INIT_GLOBAL_PER_MINUTE` | `600` | New sessions from all clients per minute. |
| `MCP_READ_TIMEOUT_SECONDS` | `60` | Deadline for receiving each HTTP request; also the keep-alive idle limit. |
| `MCP_SSE_KEEPALIVE_SECONDS` | `25` | Idle interval after which an open event stream (`GET /mcp`, a `subscriptions/listen` stream, a tool call waiting for the user) sends `: keepalive`, so proxies don't drop it (Cloudflare: ~100 s). |
| `MCP_DISABLE_WEBSOCKET` | unset | `1` = refuse WebSocket upgrades (`404`), for deployments whose clients only use Streamable HTTP. |
| `MCP_STATIC_DIR` | unset | Folder whose files are served over HTTP (not in `--stdio` mode), see [Static files](static-files.md). The server refuses to start if it is not a directory. |
| `MCP_STATIC_PREFIX` | `/` | Where `MCP_STATIC_DIR` is mounted: `/` = catch-all for every path no other route serves, `/assets` = only below `/assets/`. `/mcp`, OAuth and `/.well-known/...` endpoints always win. |
| `MCP_STATIC_MAX_AGE` | unset | Seconds; sets `Cache-Control: public, max-age=N` on static files. Unset = `no-cache` (browsers revalidate each time, answered with `304` while the file is unchanged). |
| `MCP_STATIC_MAX_FILE_BYTES` | `8388608` | Static files bigger than this (8 MB) are not served (`404`, one log line). Files are read in one piece on the I/O thread. |
| `MCP_STATIC_CACHE_BYTES` | `8388608` | Memory for cached static files (files up to 1 MB each); `0` = read every request from disk. |
| `MCP_DISABLED_PLUGINS` | unset | Comma-separated plugin names to skip (see [Bundled plugins](extending.md#bundled-plugins) for the names). |
| `MCP_OAUTH_TOKEN_KEY` | required with a sign-in plugin | 64 hex chars (32 bytes) AES-256 key for the OAuth server's client ids, codes and tokens (`oauth/crypto.hpp`). Changing it signs everyone out. |
| `MCP_OAUTH_LOGIN_MAX_ATTEMPTS` | `5` | Sign-in POSTs (`/authorize`) per client per window. |
| `MCP_OAUTH_LOGIN_WINDOW_SECONDS` | `900` | Sign-in rate-limit window. |
| `MCP_OAUTH_LOGIN_GLOBAL_MAX` | `100` | Sign-in POSTs from all clients per window. |
| `MCP_OAUTH_DEMO_SIGN_INS_PER_MINUTE` | `30` | "Try the demo" sign-ins from all clients per minute (each creates demo state). The button counts against the per-client sign-in limit but not the global one, so demo visitors can't lock real accounts out. |
| `https_proxy` / `HTTPS_PROXY` | unset | Outbound HTTP CONNECT proxy for plugin calls through `https_client.hpp` (e.g. to a plugin's cloud API). Not used for client metadata documents. |
| `MCP_TRUST_PROXY` | unset | `1` = running behind a local reverse proxy or tunnel: take the client's IP (`CF-Connecting-IP` / `X-Forwarded-For`), scheme (`X-Forwarded-Proto`) and host (`X-Forwarded-Host`) from its headers, only when the TCP peer is loopback. Affects the session rate limit, the HTTPS redirect and the URLs in OAuth metadata and pages. A forwarded host must also be in `MCP_ALLOWED_HOSTS`. |
| `MCP_ALLOWED_HOSTS` | unset | Comma-separated host names / IP addresses accepted in `Host`, `Origin` (and a trusted proxy's `X-Forwarded-Host`) besides `localhost`, `127.0.0.1` and `::1`, e.g. `mcp.example.com`. Ports are ignored. **Required for any deployment reached under another name** (public host name, LAN IP), see [Security](security.md#security-dns-rebinding-protection). |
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

<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Static files from disk

The server can serve the files of a folder (HTML, CSS, scripts, images,
fonts) next to `/mcp`, for a front page, documentation or a small web app.
The files stay on disk: change them without rebuilding or restarting.

## Configuration: `MCP_STATIC_DIR`

```bash
MCP_STATIC_DIR=examples/example_server/www ./build/mcp_example_server --port 8080 --bind 127.0.0.1
# http://127.0.0.1:8080/          -> www/index.html
# http://127.0.0.1:8080/style.css -> www/style.css
```

`run_server()` mounts the folder at `MCP_STATIC_PREFIX` (default `/`, a
catch-all) and refuses to start when the folder does not exist. Not mounted
in `--stdio` mode. The other settings are in
[Configuration](configuration.md#configuration-environment-variables):

| Variable | Default | Meaning |
|---|---|---|
| `MCP_STATIC_DIR` | unset | The folder to serve. |
| `MCP_STATIC_PREFIX` | `/` | `/` = every path no other route serves; `/assets` = only `/assets/...`. |
| `MCP_STATIC_MAX_AGE` | unset | `Cache-Control: public, max-age=N`; unset = `no-cache`. |
| `MCP_STATIC_MAX_FILE_BYTES` | 8 MB | Bigger files get `404`. |
| `MCP_STATIC_CACHE_BYTES` | 8 MB | In-memory cache; `0` = off. |

The folder is mounted after the plugins: a plugin route at exactly the same
path (`/*` for the default prefix) is replaced by it.

## API: `register_static_dir()`

A plugin or application can mount one or more folders itself
(`#include "asio_full_mcp/static_files.hpp"`):

```cpp
void register_site(McpServerState& state) {
    asio_full_mcp::StaticFileOptions options;   // all fields optional
    options.cache_control = "public, max-age=3600";
    asio_full_mcp::register_static_dir(state.http_routes, "/assets/*", "/srv/www/assets", options);
    asio_full_mcp::register_static_dir(state.http_routes, "/*", "/srv/www/site");
}
REGISTER_MCP_PLUGIN("site", register_site);
```

The route path must be a prefix route (`/x/*` or `/*`); a folder that does not
exist throws `std::invalid_argument`. `static_files_route(folder, options)`
returns the handler alone, for a route you register yourself.

| `StaticFileOptions` field | Default | Meaning |
|---|---|---|
| `cache_control` | `"no-cache"` | `Cache-Control` of every file response |
| `max_file_bytes` | 8 MB | bigger files get `404` |
| `cache_bytes` | 8 MB | total bytes kept in memory; `0` = no cache |
| `cache_max_file_bytes` | 1 MB | bigger files are read from disk each time |

`asio_full_mcp::static_file_options_from_env()` gives the options the
`MCP_STATIC_*` variables describe.

## What is served

- **Precedence.** The usual [route rules](extending.md#an-http-page): exact
  routes win over prefixes, a longer prefix over a shorter one, so a plugin's
  `/status` or `/echo/*` still answers with a folder at `/*`. `/mcp`, the OAuth
  endpoints (`/authorize`, `/token`, `/register`) and `/.well-known/...` are
  never served from the folder.
- **Built-in pages stay.** A path with no file behind it gets the server's
  usual `404` page, which lists the endpoints.
- **Directories.** `/docs` redirects (`301`) to `/docs/`, which serves
  `docs/index.html`; a directory without `index.html` is `404`. No listings.
- **Methods.** `GET` and `HEAD` (same headers, no body); others get `405`
  with `Allow: GET, HEAD`. No `Range` requests: always the whole file, and no
  `Accept-Ranges` header.
- **Content-Type** by extension: `html`/`htm`, `css`, `js`/`mjs` (UTF-8 text),
  `json`, `map`, `svg`, `png`, `jpg`/`jpeg`, `gif`, `webp`, `ico`, `txt`,
  `xml`, `wasm`, `woff`/`woff2`, `pdf`; everything else
  `application/octet-stream`. Every response has
  `X-Content-Type-Options: nosniff`, so browsers don't guess a type.
- **Revalidation.** `ETag` is weak, `W/"<size>-<modification time>"` (size in bytes, the file clock's ticks in hex): it
  changes when the file's size or modification time does (the contents are
  not hashed). `If-None-Match` with that tag (or `*`) answers `304 Not
  Modified`; without `If-None-Match`, an `If-Modified-Since` equal to the
  `Last-Modified` value (what browsers send back) does too.
- **Reading and caching.** Files are read in one piece, synchronously, on the
  I/O thread that handles the request. That is quick for web-sized files and
  keeps the code simple, but a big file would stall the other connections of
  that thread, so files above `max_file_bytes` (8 MB) are not served at all.
  Files up to 1 MB stay in an in-memory cache (8 MB in total, oldest out
  first). Each request still reads the file's size and modification time, so
  an edited file is served fresh at once.

## Security model

Everything in the folder is public; see also [Security](security.md#static-files-from-disk).

1. The raw path below the prefix is percent-decoded **once** (`%252e` stays a
   literal `%2e`); a malformed escape is refused.
2. Refused (`404`): NUL and control characters, `\`, `:` (drive letters and
   NTFS alternate data streams), a leading `/` (absolute path), and every
   segment starting with `.`, which covers `..`, `.`, `.git`, `.env` and other
   dotfiles.
3. The path is resolved with `std::filesystem::weakly_canonical` (symlinks
   followed) and must still be below the folder's canonical path, compared
   component by component. A symlink pointing outside the folder is therefore
   refused; there is no option to allow it. Hidden components are checked
   again on the resolved path.
4. Only regular files are served (no devices, sockets, directory listings).

Paths are `std::filesystem::path`s built from UTF-8, so non-ASCII names work
on Windows (wide paths) as well as on Linux and macOS.

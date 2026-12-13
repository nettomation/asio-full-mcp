<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Building

## Requirements

- CMake >= 3.20
- A C++20 compiler with coroutine support (GCC >= 10, Clang >= 14,
  MSVC >= 19.29). Built and tested in CI on Linux (GCC 14), macOS (Apple
  clang) and Windows (MSVC, Ninja); see
  [Continuous integration](#continuous-integration)
- OpenSSL development libraries (`libssl-dev` / `openssl-devel`): session
  ids, TLS, token encryption
- Internet access on the first configure: Boost 1.85 and nlohmann/json are
  fetched with CMake `FetchContent` and cached in the build directory

## Targets

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

| Binary | Contents |
|---|---|
| `build/mcp_example_server` | MCP core + the demo plugins. Skip with `-DMCP_BUILD_EXAMPLES=OFF`. |
| `build/mcp_conformance_server` | MCP core + the conformance fixture plugin, for the [official test suite](testing.md#conformance-official-mcp-test-suite); not a server to deploy. Also skipped with `-DMCP_BUILD_EXAMPLES=OFF`. |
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
`asio_full_mcp::testing`) is installed with it: see [Testing](testing.md#testing).

## Install

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
cmake --install build --prefix "$HOME/.local/asio-full-mcp"
```

This installs the CMake package `asio-full-mcp` (version 0.2.0): the static
core library, the static testing library, the public headers
`include/asio_full_mcp/` (with `testing/`) and `lib/cmake/asio-full-mcp/`
with the exported targets `asio_full_mcp::core` and `asio_full_mcp::testing`
and the CMake helpers below. No binaries are installed and the core has no
`main()`: every server brings its own `main.cpp`. Another project then uses
it like this:

```cmake
find_package(asio-full-mcp 0.2 CONFIG REQUIRED)  # -DCMAKE_PREFIX_PATH=<prefix>
asio_full_mcp_add_plugin(my_plugin SOURCES my_plugin.cpp)
asio_full_mcp_add_server(my_server PLUGINS my_plugin SOURCES main.cpp)
asio_full_mcp_add_test(my_tests PLUGINS my_plugin SOURCES test_my_plugin.cpp)
```

The package exposes only `include/asio_full_mcp/`, which is the whole plugin
API, sign-in included (`oauth_provider.hpp`); every installed header includes
only other installed headers, Boost, nlohmann/json, OpenSSL and the standard
library.

### Plugins across the package boundary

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
(`find_package(asio-full-mcp 0.2)` accepts 0.2.x), as SemVer allows breaking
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

[`examples/standalone/`](../examples/standalone/README.md) is a complete
out-of-tree project (one plugin, one server, the plugin's tests) built either against the
installed package or with `FetchContent`; copy it to start your own server.

## Your own main() and ServerOptions

The library has no `main()`; every application owns one (identity,
configuration, explicit `add_plugin()` calls, ...). The smallest:

```cpp
#include "asio_full_mcp/run_server.hpp"

int main(int argc, char* argv[]) { return asio_full_mcp::run_server(argc, argv); }
```

`run_server(argc, argv)` is `run_server(parse_server_options(argc, argv))`.
To configure the server in code, fill `asio_full_mcp::ServerOptions`
(`run_server.hpp`; one field per [command-line flag](configuration.md#running), defaults as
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
[Security: DNS-rebinding protection](security.md#security-dns-rebinding-protection).

### Lifecycle hooks: on_started and on_shutdown

Applications that run their own work next to the connections (timers,
device polling, a control loop) start and stop it with two optional hooks:

```cpp
asio_full_mcp::ServerOptions options = asio_full_mcp::parse_server_options(argc, argv);
options.on_started = [](McpServerState& state, net::any_io_executor executor) {
    // Listener bound, plugins applied; worker threads not started yet.
    net::co_spawn(executor, poll_devices(state), net::detached);
};
options.on_shutdown = [](McpServerState& state) -> net::awaitable<void> {
    // SIGINT/SIGTERM: no new connections, open ones still served.
    co_await switch_outputs_off(state);
};
return asio_full_mcp::run_server(options);
```

| Hook | When |
|---|---|
| `on_started(state, executor)` | once, after the plugins are applied and the listener is bound (or the stdio transport started), on the thread that called `run_server()`, before the worker threads run. `executor` belongs to the server's `io_context`. An exception makes `run_server()` return 1 |
| `on_shutdown(state)` | `co_spawn`ed on SIGINT/SIGTERM after the listener stopped accepting, while open connections (HTTP, WebSocket) are still served; the connection drain starts when it completes. It shares the grace period (`shutdown_grace`, default 5 s) with the drain: if it is still running then, the remaining connections are force-closed as without the hook. An exception is logged and the drain starts. Not called when stdio mode ends because stdin closed |

Without hooks the shutdown sequence is unchanged.

**Grace period.** `options.shutdown_grace` (`std::optional<std::chrono::milliseconds>`)
is the whole budget of the graceful termination, counted from the signal:

1. the listener stops accepting;
2. `on_shutdown` runs (if set) while open connections are still served;
3. when it completes (or at the deadline), the open connections are told to
   end and drained;
4. at the deadline, connections still open are force-closed; the
   `io_context` then gets at most 2 s more to stop.

The hook and the drain share this one deadline; time the hook uses is
gone from the drain. Unset, `MCP_SHUTDOWN_GRACE_MS` decides (default
`5000`). A negative value makes `run_server()` return 1; there is no upper
bound. Apps whose `on_shutdown` drives hardware to a safe state and needs
longer than 5 s raise it:

```cpp
options.shutdown_grace = std::chrono::seconds(15);
```

`run_server(options)` returns 1 with a message when only one of
`cert_file`/`key_file` is set, `bind_address` is not an IP address or TLS
can't be initialised. All other settings stay environment variables
([Configuration](configuration.md#configuration-environment-variables)).

## Continuous integration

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
`mcp_conformance_server` (see [Conformance](testing.md#conformance-official-mcp-test-suite)).

`.github/workflows/portability.yml` builds everything and runs the two
test binaries plus a stdio smoke test of the servers on macOS (Apple clang,
Homebrew OpenSSL) and Windows (MSVC + Ninja, the runner's OpenSSL) on every
pull request and push to `main`; a failing platform fails the check. It can
also be started manually for one platform (Actions -> Run workflow, input
`platforms`: `all`/`windows`/`macos`).
MSVC-specific compiler settings (`/bigobj`, `/utf-8`, `NOMINMAX`, ...) are
in `CMakeLists.txt`.

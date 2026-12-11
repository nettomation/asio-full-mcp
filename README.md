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
- **Static files** from a folder on disk (`MCP_STATIC_DIR` or
  `register_static_dir()`), next to `/mcp`.
- **OAuth 2.1 sign-in** for plugins (authorization server in the core), so
  users can add a server to Claude, ChatGPT and other MCP apps.
- **Demo plugins** show each extension point
  (`examples/example_server/plugins/`, built into `mcp_example_server`).
- **Installable CMake package** (`asio_full_mcp::core`) with a test target
  (`asio_full_mcp::testing`) for testing your own plugins.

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
Streamable HTTP and WebSocket (see [Running](docs/configuration.md#running)):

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
(`cmake --install build --prefix <prefix>`, see [Install](docs/building.md#install); then
configure your project with `-DCMAKE_PREFIX_PATH=<prefix>`) or fetched at a
release tag:

```cmake
find_package(asio-full-mcp 0.2 CONFIG REQUIRED)

# or, without an install step:
# include(FetchContent)
# FetchContent_Declare(asio_full_mcp
#     GIT_REPOSITORY https://github.com/nettomation/asio-full-mcp.git
#     GIT_TAG v0.2.0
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
`test_hello_plugin.cpp`, details in [Testing](docs/testing.md#testing)).

---
---

## What's supported

- **Transports:** stdio, Streamable HTTP (with Server-Sent Events) and
  WebSocket, over plain TCP or TLS.
- **MCP revisions:** 2025-11-25 (session-based) and 2026-07-28 (stateless,
  in progress), chosen per request on the same endpoint.
- **OAuth 2.1:** resource server and authorization server in the core
  (dynamic client registration, PKCE), sign-in pages per plugin.
- **Platforms:** Linux, macOS and Windows (CI builds all three).

---

## Documentation

- [docs/building.md](docs/building.md): requirements, CMake targets, install, plugins across the package boundary, your own `main()`, CI.
- [docs/configuration.md](docs/configuration.md): running the server, HTTPS with a local CA, environment variables.
- [docs/extending.md](docs/extending.md): writing plugins (tools, resources, prompts, pages, sign-in), progress, logging, elicitation, change notifications.
- [docs/protocol.md](docs/protocol.md): protocol revisions, HTTP and WebSocket details, sessions, transport differences, shutdown.
- [docs/static-files.md](docs/static-files.md): serving a folder from disk (`MCP_STATIC_DIR`, `register_static_dir()`).
- [docs/security.md](docs/security.md): DNS-rebinding protection, OAuth 2.1 authentication, public deployment.
- [docs/architecture.md](docs/architecture.md): repository layout, how a request flows, module reference (for contributors).
- [docs/testing.md](docs/testing.md): test support for plugins, the test suites, the official MCP conformance suite.

---

## Known limitations

- TLS and the stdio transport have no automated end-to-end tests (HTTP and
  WebSocket do, over plain TCP).
- Registries have no locking; change them at runtime only with
  `--threads 1` (see [Change notifications](docs/extending.md#change-notifications-list_changed-and-resource-updates)).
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

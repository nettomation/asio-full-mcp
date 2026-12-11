# Standalone example: an MCP server outside this repository

A minimal project that uses asio-full-mcp as a library: one plugin with one
tool (`hello`, in `hello_plugin.cpp`) and the server's own `main()`
(`main.cpp`: sets the server's identity, then calls
`asio_full_mcp::run_server(argc, argv)`). Copy this directory to start a
project of your own. It is not part of this repository's build; CI builds it
both ways below.

```cmake
asio_full_mcp_add_plugin(hello_plugin SOURCES hello_plugin.cpp)
asio_full_mcp_add_server(hello_server PLUGINS hello_plugin SOURCES main.cpp)
```

`SOURCES` of `asio_full_mcp_add_server()` is required: the library has no
`main()`, every server brings its own.

## Testing the plugin

`test_hello_plugin.cpp` tests the plugin with `asio_full_mcp::testing`, the
library's test framework and helpers (installed with the package):

```cmake
asio_full_mcp_add_test(hello_tests PLUGINS hello_plugin SOURCES test_hello_plugin.cpp)
```

`asio_full_mcp_add_test()` links the test files with the core, the plugin
and `asio_full_mcp::testing`, which brings the test runner's `main()`. The
headers are under `asio_full_mcp/testing/`: `test_framework.hpp`
(`TEST_CASE`, `REQUIRE`, `REQUIRE_EQ`), `test_helpers.hpp`
(`asio_full_mcp::testing::make_server()`, `asio_full_mcp::testing::dispatch()`: one JSON-RPC request
through the same dispatcher the transports use), `oauth_test_helpers.hpp`
(`asio_full_mcp::testing::oauth`: a server on a loopback port with an HTTP
client, a fake OAuth sign-in, `TestKey`), `access_tokens.hpp`
(`asio_full_mcp::testing::make_access_token()`: an access token for any
subject, for plugins with their own sign-in; see the last test in
`test_hello_plugin.cpp`) and `test_env.hpp` (setting environment variables
portably). Run
`./build/hello_tests`; it exits non-zero when a test fails.

## Configuring the server in code

`main.cpp` passes the command line to `run_server()`. To set options in code
instead, fill `asio_full_mcp::ServerOptions` (`run_server.hpp`, one field per
command-line flag) and call `run_server(options)`:

```cpp
#include <asio_full_mcp/run_server.hpp>

int main(int argc, char* argv[]) {
    asio_full_mcp::ServerOptions options = asio_full_mcp::parse_server_options(argc, argv);
    options.port = 9000;
    options.bind_address = "127.0.0.1";
    return asio_full_mcp::run_server(options);
}
```

## Against an installed package

```bash
# in the asio-full-mcp checkout
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
cmake --install build --prefix "$HOME/.local/asio-full-mcp"

# in this directory (or your copy of it)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$HOME/.local/asio-full-mcp"
cmake --build build -j$(nproc)
```

`find_package(asio-full-mcp 0.1 CONFIG REQUIRED)` provides the targets
`asio_full_mcp::core` and `asio_full_mcp::testing` and the helpers
`asio_full_mcp_add_plugin()`, `asio_full_mcp_add_server()` and
`asio_full_mcp_add_test()`. Only OpenSSL has to come from the system.

## With FetchContent (no install step)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSTANDALONE_USE_FETCHCONTENT=ON
cmake --build build -j$(nproc)
```

This fetches the repository (`ASIO_FULL_MCP_GIT_REPOSITORY`, at
`ASIO_FULL_MCP_GIT_TAG`, default the release tag `v0.2.0`) and builds the library as part of
this project; add `-DFETCHCONTENT_SOURCE_DIR_ASIO_FULL_MCP=<checkout>` to
use a local checkout instead. As a subproject asio-full-mcp builds only the
library and the helpers: its own servers and tests
(`ASIO_FULL_MCP_BUILD_APPS`, `ASIO_FULL_MCP_BUILD_TESTS`), the public header
check and its install rules are off unless you turn them on.

## Try it

```bash
printf '%s\n' \
  '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"t","version":"1"}}}' \
  '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"hello","arguments":{"name":"MCP"}}}' \
  | ./build/hello_server --stdio
```

Without `--stdio` it serves Streamable HTTP and WebSocket (see
[docs/configuration.md](../../docs/configuration.md) for options and environment variables).

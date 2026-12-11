<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Documentation

The [README](../README.md) has the quick start and the minimal library
example. Topics:

| File | Contents |
|---|---|
| [building.md](building.md) | Requirements, CMake targets, install, plugins across the package boundary, your own `main()` and `ServerOptions`, continuous integration |
| [configuration.md](configuration.md) | Running the server, HTTPS with a local CA, configuration (environment variables) |
| [extending.md](extending.md) | Plugins: tools, required client capabilities, resources, prompts, HTTP pages, protecting /mcp with OAuth, sign-in; streaming tool calls, logging, elicitation, change notifications; bundled plugins |
| [protocol.md](protocol.md) | Protocol versions, revision 2026-07-28, HTTP, server identity and icon, session lifecycle, WebSocket, transport differences, graceful shutdown |
| [static-files.md](static-files.md) | Serving a folder from disk (`MCP_STATIC_DIR`, `register_static_dir()`): rules, caching, security model |
| [security.md](security.md) | DNS-rebinding protection, OAuth 2.1 authentication, sign-in page protection, public deployment |
| [architecture.md](architecture.md) | Repository layout, how a request flows, module reference (for contributors) |
| [testing.md](testing.md) | Test support for plugins, test suites, the official MCP conformance suite |

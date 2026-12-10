# Copyright 2026 Ocenasek Labs, s.r.o.
# SPDX-License-Identifier: Apache-2.0

# Minimal MCP server built on asio-full-mcp from OUTSIDE its repository:
# a template to copy into a project of your own. See README.md.
cmake_minimum_required(VERSION 3.20)
project(standalone_mcp_server VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Where asio-full-mcp comes from:
#   OFF (default)  an installed package: -DCMAKE_PREFIX_PATH=<install prefix>
#   ON             FetchContent: downloads ASIO_FULL_MCP_GIT_REPOSITORY at
#                  ASIO_FULL_MCP_GIT_TAG, or uses a local checkout given with
#                  -DFETCHCONTENT_SOURCE_DIR_ASIO_FULL_MCP=<dir>
option(STANDALONE_USE_FETCHCONTENT "Get asio-full-mcp with FetchContent instead of find_package" OFF)
set(ASIO_FULL_MCP_GIT_REPOSITORY "https://github.com/nettomation/asio-full-mcp.git" CACHE STRING "asio-full-mcp repository (FetchContent)")
set(ASIO_FULL_MCP_GIT_TAG "v0.1.0" CACHE STRING "asio-full-mcp branch, tag or commit (FetchContent)")

if(STANDALONE_USE_FETCHCONTENT)
    include(FetchContent)
    FetchContent_Declare(asio_full_mcp
        GIT_REPOSITORY ${ASIO_FULL_MCP_GIT_REPOSITORY}
        GIT_TAG ${ASIO_FULL_MCP_GIT_TAG}
        GIT_SHALLOW TRUE
    )
    # As a subproject it builds only the library and the helpers (no
    # servers, tests or install rules of its own).
    FetchContent_MakeAvailable(asio_full_mcp)
else()
    find_package(asio-full-mcp 0.1 CONFIG REQUIRED)
endif()

# The plugin: an OBJECT library, so its REGISTER_MCP_PLUGIN initializer is
# linked into the server (a static library would silently lose it).
asio_full_mcp_add_plugin(hello_plugin SOURCES hello_plugin.cpp)

# The server: its own main() (main.cpp, calls asio_full_mcp::run_server())
# + the core + the plugin.
asio_full_mcp_add_server(hello_server PLUGINS hello_plugin SOURCES main.cpp)

# The plugin's tests: the test files + the core + the plugin +
# asio_full_mcp::testing (test framework, test runner main(), helpers).
# Run ./hello_tests (non-zero exit when a test fails), or via ctest.
enable_testing()
asio_full_mcp_add_test(hello_tests PLUGINS hello_plugin SOURCES test_hello_plugin.cpp)
add_test(NAME hello_tests COMMAND hello_tests)

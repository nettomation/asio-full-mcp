# Copyright 2026 Ocenasek Labs, s.r.o.
# SPDX-License-Identifier: Apache-2.0

# CMake helpers for building MCP servers from asio-full-mcp plugins.
#
# Shipped with the installed package (included by asio-full-mcpConfig.cmake,
# so find_package(asio-full-mcp) provides them) and used by this repository's
# own CMakeLists.txt.
#
#   asio_full_mcp_add_plugin(<target> SOURCES <src>... [LINK_LIBRARIES <lib>...])
#
#     Builds the plugin sources as an OBJECT library linked to the core.
#     LINK_LIBRARIES are further (PUBLIC) dependencies of the plugin.
#
#   asio_full_mcp_add_server(<target> PLUGINS <plugin>... SOURCES <src>...
#                            [LINK_LIBRARIES <lib>...])
#
#     Builds a server executable from the application's SOURCES (required:
#     they contain its main(), usually calling asio_full_mcp::run_server()),
#     the core and the given plugin targets. LINK_LIBRARIES are extra
#     (PRIVATE) libraries. The library has no main() of its own.
#
#   asio_full_mcp_add_test(<target> PLUGINS <plugin>... SOURCES <src>...
#                          [LINK_LIBRARIES <lib>...])
#
#     Builds a test executable from the test SOURCES (TEST_CASEs, see
#     asio_full_mcp/testing/test_framework.hpp), the core, the given plugin
#     targets and asio_full_mcp::testing, which brings the test runner's
#     main(). Run the executable (or register it with add_test()); it exits
#     non-zero when a test fails.
#
# Why: plugins register themselves from a static initializer
# (REGISTER_MCP_PLUGIN). Nothing else references a plugin's object file, so a
# linker silently drops it from a static archive (add_library(... STATIC))
# and the server starts without the plugin's tools. OBJECT libraries link
# their object files into the executable unconditionally, so
# asio_full_mcp_add_server() accepts only OBJECT libraries as PLUGINS and
# stops with an error for anything else. A plugin that has to live in a
# static library can be registered explicitly instead:
# asio_full_mcp::add_plugin() (plugin_registry.hpp) in your own main().
#
# Configuration (global properties, set before the helpers are used; the
# defaults fit the installed package):
#   ASIO_FULL_MCP_CORE_TARGET   what a server links for the core
#                               (default: asio_full_mcp::core)
#   ASIO_FULL_MCP_PLUGIN_DEPS   what a plugin links for the plugin API
#                               (default: asio_full_mcp::core)
#   ASIO_FULL_MCP_TESTING_TARGET  what a test links for the test framework
#                               (default: asio_full_mcp::testing)

include_guard(GLOBAL)

function(_asio_full_mcp_setting out property default)
    get_property(value GLOBAL PROPERTY ${property})
    if(NOT value)
        set(value "${default}")
    endif()
    set(${out} "${value}" PARENT_SCOPE)
endfunction()

function(asio_full_mcp_add_plugin target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "SOURCES;LINK_LIBRARIES")
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "asio_full_mcp_add_plugin(${target}): unknown arguments: ${ARG_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "asio_full_mcp_add_plugin(${target}): SOURCES is required")
    endif()
    _asio_full_mcp_setting(plugin_deps ASIO_FULL_MCP_PLUGIN_DEPS asio_full_mcp::core)

    add_library(${target} OBJECT ${ARG_SOURCES})
    target_link_libraries(${target} PUBLIC ${plugin_deps} ${ARG_LINK_LIBRARIES})
endfunction()

# Stops with an error unless every entry of `plugins` is an OBJECT library.
function(_asio_full_mcp_check_plugins caller plugins)
    foreach(plugin IN LISTS plugins)
        if(NOT TARGET ${plugin})
            message(FATAL_ERROR "${caller}: plugin '${plugin}' is not a target")
        endif()
        set(real ${plugin})
        get_target_property(aliased ${plugin} ALIASED_TARGET)
        if(aliased)
            set(real ${aliased})
        endif()
        get_target_property(type ${real} TYPE)
        if(NOT type STREQUAL "OBJECT_LIBRARY")
            message(FATAL_ERROR
                "${caller}: plugin '${plugin}' is a ${type}, not an "
                "OBJECT library. A linker drops REGISTER_MCP_PLUGIN initializers from static "
                "archives, so the plugin would be missing at run time. Create it with "
                "asio_full_mcp_add_plugin(), or link the library normally and register its "
                "plugins with asio_full_mcp::add_plugin() in your own main().")
        endif()
    endforeach()
endfunction()

function(asio_full_mcp_add_server target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "PLUGINS;SOURCES;LINK_LIBRARIES")
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "asio_full_mcp_add_server(${target}): unknown arguments: ${ARG_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT ARG_PLUGINS)
        message(FATAL_ERROR "asio_full_mcp_add_server(${target}): PLUGINS is required")
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR
            "asio_full_mcp_add_server(${target}): SOURCES is required and must contain the "
            "application's main() (the library has none), e.g. a main.cpp with "
            "int main(int argc, char* argv[]) { return asio_full_mcp::run_server(argc, argv); }")
    endif()
    _asio_full_mcp_check_plugins("asio_full_mcp_add_server(${target})" "${ARG_PLUGINS}")
    _asio_full_mcp_setting(core_target ASIO_FULL_MCP_CORE_TARGET asio_full_mcp::core)

    add_executable(${target} ${ARG_SOURCES})
    target_link_libraries(${target} PRIVATE ${core_target} ${ARG_PLUGINS} ${ARG_LINK_LIBRARIES})
endfunction()

function(asio_full_mcp_add_test target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "PLUGINS;SOURCES;LINK_LIBRARIES")
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "asio_full_mcp_add_test(${target}): unknown arguments: ${ARG_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "asio_full_mcp_add_test(${target}): SOURCES (the test files) is required")
    endif()
    _asio_full_mcp_check_plugins("asio_full_mcp_add_test(${target})" "${ARG_PLUGINS}")
    _asio_full_mcp_setting(core_target ASIO_FULL_MCP_CORE_TARGET asio_full_mcp::core)
    _asio_full_mcp_setting(testing_target ASIO_FULL_MCP_TESTING_TARGET asio_full_mcp::testing)

    add_executable(${target} ${ARG_SOURCES})
    target_link_libraries(${target} PRIVATE ${testing_target} ${core_target} ${ARG_PLUGINS} ${ARG_LINK_LIBRARIES})
endfunction()

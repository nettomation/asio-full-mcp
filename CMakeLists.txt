# Copyright 2026 Ocenasek Labs, s.r.o.
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
# The library's version (SemVer). It is the version of the installed CMake
# package asio-full-mcp (find_package(asio-full-mcp 0.2 CONFIG)).
project(asio_full_mcp VERSION 0.2.0 LANGUAGES CXX)

# Require C++20 for coroutines (co_await / net::awaitable)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile_commands.json for IDE autocomplete (VS Code, CLion, clangd)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Install rules for the CMake package (asio_full_mcp::core, see section 5).
# On by default when this is the top-level project, off when it is added to
# another project with add_subdirectory()/FetchContent.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(ASIO_FULL_MCP_IS_TOP_LEVEL ON)
else()
    set(ASIO_FULL_MCP_IS_TOP_LEVEL OFF)
endif()
option(ASIO_FULL_MCP_INSTALL "Generate install rules for the asio-full-mcp CMake package" ${ASIO_FULL_MCP_IS_TOP_LEVEL})
# The repository's own binaries (mcp_example_server, mcp_conformance_server,
# the plugins) and the tests are built only for the top-level project by default:
# a project that adds this one with add_subdirectory()/FetchContent gets the
# library (asio_full_mcp::core, asio_full_mcp::testing) and the helpers, not
# our servers and tests.
option(ASIO_FULL_MCP_BUILD_APPS "Build mcp_example_server and mcp_conformance_server" ${ASIO_FULL_MCP_IS_TOP_LEVEL})
option(ASIO_FULL_MCP_BUILD_TESTS "Build mcp_server_tests and mcp_conformance_tests" ${ASIO_FULL_MCP_IS_TOP_LEVEL})
option(ASIO_FULL_MCP_USE_SYSTEM_DEPS
    "Use an installed Boost and nlohmann_json (find_package) instead of downloading them" OFF)

include(GNUInstallDirs)

# Versions the library is built and tested with. The installed package asks
# for exactly these versions (the core's compiled code inlines Boost.Asio/
# Beast and nlohmann/json templates, so a consumer must see the same headers).
set(ASIO_FULL_MCP_BOOST_VERSION 1.85.0)
set(ASIO_FULL_MCP_JSON_VERSION 3.11.3)

find_package(Threads REQUIRED)

if(ASIO_FULL_MCP_USE_SYSTEM_DEPS)
    # 1+2. Boost and nlohmann/json from an installation (distribution packages
    #      or a prefix on CMAKE_PREFIX_PATH). Asio, Beast and System are
    #      header-only; their own targets exist only in CMake-built Boost
    #      installations, so they are optional and Boost::headers is enough.
    find_package(Boost ${ASIO_FULL_MCP_BOOST_VERSION} CONFIG REQUIRED
        OPTIONAL_COMPONENTS system asio beast)
    find_package(OpenSSL REQUIRED)
    find_package(nlohmann_json ${ASIO_FULL_MCP_JSON_VERSION} CONFIG REQUIRED)
    set(ASIO_FULL_MCP_BOOST_VERSION ${Boost_VERSION})
    set(ASIO_FULL_MCP_JSON_VERSION ${nlohmann_json_VERSION})
    set(ASIO_FULL_MCP_BOOST_COMPONENTS "")
    set(ASIO_FULL_MCP_BOOST_TARGETS Boost::headers)
    foreach(component system asio beast)
        if(TARGET Boost::${component})
            list(APPEND ASIO_FULL_MCP_BOOST_COMPONENTS ${component})
            list(APPEND ASIO_FULL_MCP_BOOST_TARGETS Boost::${component})
        endif()
    endforeach()
else()
    # 1. Fetch Boost (Asio, Beast, System) via FetchContent since the system
    #    does not have a full Boost development install.
    include(FetchContent)

    # Treat the fetched dependencies as system headers (CMake >= 3.25), so
    # warnings from inside Boost or nlohmann/json do not count as ours.
    # Imported targets from ASIO_FULL_MCP_USE_SYSTEM_DEPS already are.
    set(_asio_full_mcp_fetch_system)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
        set(_asio_full_mcp_fetch_system SYSTEM)
    endif()

    set(BOOST_INCLUDE_LIBRARIES asio beast system)
    set(BOOST_ENABLE_CMAKE ON)
    if(ASIO_FULL_MCP_INSTALL)
        # The installed package needs these exact headers: install the
        # fetched Boost subset (with its BoostConfig.cmake) and nlohmann/json
        # (with nlohmann_jsonConfig.cmake) into the same prefix. Only adds
        # install rules; the build itself is unchanged.
        set(BOOST_SKIP_INSTALL_RULES OFF)
        set(JSON_Install ON)
    endif()

    FetchContent_Declare(
        Boost
        URL https://github.com/boostorg/boost/releases/download/boost-${ASIO_FULL_MCP_BOOST_VERSION}/boost-${ASIO_FULL_MCP_BOOST_VERSION}-cmake.tar.xz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        ${_asio_full_mcp_fetch_system}
    )
    FetchContent_MakeAvailable(Boost)

    find_package(OpenSSL REQUIRED)

    # 2. Fetch nlohmann/json automatically
    FetchContent_Declare(
        nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v${ASIO_FULL_MCP_JSON_VERSION}/json.tar.xz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        ${_asio_full_mcp_fetch_system}
    )
    FetchContent_MakeAvailable(nlohmann_json)

    set(ASIO_FULL_MCP_BOOST_COMPONENTS system asio beast)
    set(ASIO_FULL_MCP_BOOST_TARGETS Boost::headers Boost::system Boost::asio Boost::beast)
endif()

# Libraries every target (and every consumer of the installed package) links.
set(ASIO_FULL_MCP_LINK_DEPS
    ${ASIO_FULL_MCP_BOOST_TARGETS}
    Threads::Threads
    nlohmann_json::nlohmann_json
    OpenSSL::SSL
    OpenSSL::Crypto
)

# 3. Build targets
#
#    mcp_core             the MCP library: registries, dispatcher, transports
#                         (src/transport), OAuth authorization server
#                         (src/oauth) and run_server()
#    mcp_example_plugins  demo plugins in examples/example_server/plugins
#                         (multiply, slow_countdown, server resources,
#                         service logs, greet_me, oauth_demo)
#
#    asio_full_mcp_core   static library made from mcp_core's objects
#                         (alias asio_full_mcp::core): the installed and
#                         exported library (section 5); the binaries below
#                         link the OBJECT library instead
#    asio_full_mcp_testing  test framework, test runner main() and test
#                         helpers (alias asio_full_mcp::testing), public API
#                         only; installed and exported too
#
#    mcp_example_server   its own main (examples/example_server/main.cpp)
#                         + core + demo plugins (MCP_BUILD_EXAMPLES, default ON)
#    mcp_conformance_server  examples/conformance_server/main.cpp + core +
#                         mcp_conformance_plugin, the fixtures of the official
#                         MCP conformance suite (MCP_BUILD_EXAMPLES); test
#                         fixture only, never installed
#    mcp_server_tests     the core's unit/integration tests (section 4)
#    mcp_conformance_tests  the conformance plugin's tests (public API and
#                         asio_full_mcp::testing only, like an application's
#                         plugin tests)
#
#    The plugins, servers and tests are built when ASIO_FULL_MCP_BUILD_APPS /
#    ASIO_FULL_MCP_BUILD_TESTS are on (default: only as top-level project).
#
#    OBJECT libraries, not static ones: plugins register themselves from
#    static initializers (REGISTER_MCP_PLUGIN), which a linker drops from a
#    static archive because nothing references them. The plugin libraries
#    and servers are made with asio_full_mcp_add_plugin() and
#    asio_full_mcp_add_server() (cmake/AsioFullMcpHelpers.cmake), the same
#    helpers the installed package gives other projects. Every server has
#    its own main.cpp (passed in SOURCES); the library has no main().
option(MCP_BUILD_EXAMPLES "Build mcp_example_server with the demo plugins" ON)

# Dependencies, include paths and platform settings shared by all targets.
#
#    mcp_deps           the public plugin API only: include/ (#include
#                       "asio_full_mcp/...") plus the dependencies. Plugins
#                       compile against this, exactly what an installed
#                       package gives them (asio_full_mcp::core).
#    mcp_internal_deps  adds src/, the internal core headers: for mcp_core
#                       and the tests, never for plugins.
# include/asio_full_mcp/version.hpp is generated (ASIO_FULL_MCP_VERSION from
# the project version) into the build tree and installed with the headers.
set(ASIO_FULL_MCP_GENERATED_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/generated/include)
configure_file(cmake/version.hpp.in ${ASIO_FULL_MCP_GENERATED_INCLUDE}/asio_full_mcp/version.hpp @ONLY)

add_library(mcp_deps INTERFACE)
target_include_directories(mcp_deps INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include ${ASIO_FULL_MCP_GENERATED_INCLUDE})
target_link_libraries(mcp_deps INTERFACE ${ASIO_FULL_MCP_LINK_DEPS})
# C++20 for plugins of a parent project too (add_subdirectory/FetchContent).
target_compile_features(mcp_deps INTERFACE cxx_std_20)
if(WIN32)
    # Required Windows definitions for Boost.Asio
    target_compile_definitions(mcp_deps INTERFACE _WIN32_WINNT=0x0A00)
    target_link_libraries(mcp_deps INTERFACE ws2_32 mswsock)
endif()
if(MSVC)
    # /bigobj: translation units with Beast/Asio coroutines exceed MSVC's
    #   default limit of sections per object file (error C1128).
    # /utf-8: the sources are UTF-8 (without a byte order mark); otherwise
    #   MSVC reads them in the local code page (warning C4819, wrong bytes
    #   in string literals).
    target_compile_options(mcp_deps INTERFACE /bigobj /utf-8)
    # NOMINMAX: <windows.h> (included by Asio) would otherwise define min()
    #   and max() macros that break std::min/std::max.
    # WIN32_LEAN_AND_MEAN: leaves the rarely used parts out of <windows.h>.
    # _CRT_SECURE_NO_WARNINGS: MSVC deprecates standard C functions such as
    #   std::getenv in favour of its own *_s variants (warning C4996); the
    #   code stays standard C++.
    target_compile_definitions(mcp_deps INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

add_library(mcp_internal_deps INTERFACE)
target_include_directories(mcp_internal_deps INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(mcp_internal_deps INTERFACE mcp_deps)

# Strict compiler warnings for our own code
function(mcp_strict_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # False positive: Asio allocates coroutine frames with
            # aligned_alloc and its matching operator delete frees them with
            # free(); after inlining, some GCC versions and optimisation
            # levels report this pair as mismatched. Warning flags do not
            # change the generated code.
            target_compile_options(${target} PRIVATE -Wno-mismatched-new-delete)
        endif()
    endif()
endfunction()

# Plugin, server and test helpers, also installed with the package
# (section 5). The installed versions link asio_full_mcp::core and
# asio_full_mcp::testing; in this tree plugins compile against mcp_deps and
# servers and tests link the mcp_core OBJECT library.
set_property(GLOBAL PROPERTY ASIO_FULL_MCP_CORE_TARGET mcp_core)
set_property(GLOBAL PROPERTY ASIO_FULL_MCP_PLUGIN_DEPS mcp_deps)
set_property(GLOBAL PROPERTY ASIO_FULL_MCP_TESTING_TARGET asio_full_mcp_testing)
include(cmake/AsioFullMcpHelpers.cmake)

add_library(mcp_core OBJECT
    src/server_state.cpp
    src/dispatcher.cpp
    src/rpc_session.cpp
    src/mcp_auth.cpp
    src/static_files.cpp
    src/host_validation.cpp
    src/run_server.cpp
    src/oauth/server.cpp
    src/transport/stdio_transport.cpp
    src/transport/http_transport.cpp
    src/transport/http_mcp_endpoint.cpp
    src/transport/http_sse.cpp
    src/transport/http_listener.cpp
    src/transport/http_response.cpp
    src/transport/ws_transport.cpp
    src/transport/app_ws_transport.cpp
)
target_link_libraries(mcp_core PUBLIC mcp_deps PRIVATE mcp_internal_deps)
mcp_strict_warnings(mcp_core)
if(ASIO_FULL_MCP_BUILD_APPS OR ASIO_FULL_MCP_BUILD_TESTS)
asio_full_mcp_add_plugin(mcp_example_plugins SOURCES
    examples/example_server/plugins/multiply_tool_plugin.cpp
    examples/example_server/plugins/slow_countdown_tool_plugin.cpp
    examples/example_server/plugins/server_resources_plugin.cpp
    examples/example_server/plugins/service_logs_plugin.cpp
    examples/example_server/plugins/greet_me_tool_plugin.cpp
    examples/example_server/plugins/oauth_demo_plugin.cpp
    examples/example_server/plugins/echo_page_plugin.cpp
    examples/example_server/plugins/call_log_plugin.cpp
    examples/example_server/plugins/feature_switch_plugin.cpp
    examples/example_server/plugins/ws_echo_plugin.cpp
)
mcp_strict_warnings(mcp_example_plugins)
# The fixtures of the official MCP conformance suite (test_simple_text,
# test://static-text, ...): only in mcp_conformance_server and its tests.
asio_full_mcp_add_plugin(mcp_conformance_plugin SOURCES
    examples/conformance_server/plugins/conformance_plugin.cpp
)
mcp_strict_warnings(mcp_conformance_plugin)
endif()

# The core as a real library for other projects (installed, see section 5).
# Built from mcp_core's object files, so nothing is compiled twice. Its
# usage requirements name only the public headers (include/asio_full_mcp/),
# never src/. Plugins linked against it must still be compiled into the
# executable itself (asio_full_mcp_add_plugin(), sources or OBJECT library):
# their static initializers are dropped when they sit in an archive.
add_library(asio_full_mcp_core STATIC $<TARGET_OBJECTS:mcp_core>)
add_library(asio_full_mcp::core ALIAS asio_full_mcp_core)
set_target_properties(asio_full_mcp_core PROPERTIES EXPORT_NAME core)
target_include_directories(asio_full_mcp_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${ASIO_FULL_MCP_GENERATED_INCLUDE}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(asio_full_mcp_core PUBLIC cxx_std_20)
target_link_libraries(asio_full_mcp_core PUBLIC ${ASIO_FULL_MCP_LINK_DEPS})
if(WIN32)
    target_compile_definitions(asio_full_mcp_core PUBLIC _WIN32_WINNT=0x0A00)
    target_link_libraries(asio_full_mcp_core PUBLIC ws2_32 mswsock)
endif()
if(MSVC)
    # Every file that includes the public headers compiles Beast/Asio, so
    # users of the package need /bigobj too (see mcp_deps above). The other
    # MSVC settings of mcp_deps are left to the using project.
    target_compile_options(asio_full_mcp_core PUBLIC /bigobj)
endif()

# Testing support (asio_full_mcp::testing), for the core tests here and for
# applications' plugin tests against the installed package: the test
# framework (asio_full_mcp/testing/test_framework.hpp), the test runner's
# main() (tests/support/test_main.cpp, so a test binary needs no main of its
# own), test servers and dispatch (test_helpers.hpp), loopback HTTP server
# and fake OAuth sign-in (oauth_test_helpers.hpp) and portable setenv
# (test_env.hpp) and sealed access tokens for any subject
# (access_tokens.hpp). Its headers use the public API only (checked by the
# public header check below); access_tokens.cpp is compiled against the
# core's internal token code (src/oauth/), which is not installed. The core
# tests add the internal headers themselves.
# In this tree it links mcp_deps, since the tests link the mcp_core objects;
# installed, it links asio_full_mcp::core.
add_library(asio_full_mcp_testing STATIC
    tests/support/test_main.cpp
    tests/support/access_tokens.cpp
)
target_include_directories(asio_full_mcp_testing PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_library(asio_full_mcp::testing ALIAS asio_full_mcp_testing)
set_target_properties(asio_full_mcp_testing PROPERTIES EXPORT_NAME testing)
target_link_libraries(asio_full_mcp_testing PUBLIC
    $<BUILD_INTERFACE:mcp_deps>
    $<INSTALL_INTERFACE:asio_full_mcp::core>
)
mcp_strict_warnings(asio_full_mcp_testing)

if(ASIO_FULL_MCP_BUILD_APPS OR ASIO_FULL_MCP_BUILD_TESTS)
    # Plugins see the public API only: no plugin target may have src/ on its
    # include path (they would compile here but not against the installed
    # package). Checked for every plugin library made above.
    foreach(target mcp_example_plugins mcp_conformance_plugin)
        get_target_property(plugin_links ${target} LINK_LIBRARIES)
        if(mcp_internal_deps IN_LIST plugin_links OR mcp_core IN_LIST plugin_links)
            message(FATAL_ERROR "${target} links internal core headers (src/); plugins must use include/ only")
        endif()
    endforeach()
endif()

if(ASIO_FULL_MCP_BUILD_APPS AND MCP_BUILD_EXAMPLES)
    asio_full_mcp_add_server(mcp_example_server PLUGINS mcp_example_plugins
        SOURCES examples/example_server/main.cpp)
    # Test fixture for the official MCP conformance suite (docs/testing.md
    # "Conformance", CI job "conformance"); not a server to deploy.
    asio_full_mcp_add_server(mcp_conformance_server PLUGINS mcp_conformance_plugin
        SOURCES examples/conformance_server/main.cpp)
endif()

# Public header check: every header in include/asio_full_mcp/ must compile on
# its own (a translation unit that includes only that header) with nothing
# but the public include path and the dependencies, i.e. what the installed
# package provides (asio_full_mcp::core's usage requirements). Catches a
# public header that includes an internal one (src/) or misses an include.
# Part of the normal build; new headers are picked up at the next configure.
option(ASIO_FULL_MCP_HEADER_CHECK "Compile each public header standalone during the build" ${ASIO_FULL_MCP_IS_TOP_LEVEL})
if(ASIO_FULL_MCP_HEADER_CHECK)
    file(GLOB public_headers CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/include/asio_full_mcp
        ${CMAKE_CURRENT_SOURCE_DIR}/include/asio_full_mcp/*.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/include/asio_full_mcp/testing/*.hpp)
    set(header_check_sources "")
    foreach(header IN LISTS public_headers)
        string(REPLACE ".hpp" ".cpp" source_name "${header}")
        set(source ${CMAKE_CURRENT_BINARY_DIR}/header_check/${source_name})
        file(CONFIGURE OUTPUT ${source} CONTENT "#include <asio_full_mcp/${header}>\n" @ONLY)
        list(APPEND header_check_sources ${source})
    endforeach()
    add_library(asio_full_mcp_header_check OBJECT ${header_check_sources})
    target_link_libraries(asio_full_mcp_header_check PRIVATE asio_full_mcp_core)
    mcp_strict_warnings(asio_full_mcp_header_check)
    if(MSVC)
        # The same MSVC settings as our own code (mcp_deps above), so the
        # check reports real problems, not C4996 for std::getenv.
        target_compile_options(asio_full_mcp_header_check PRIVATE /utf-8)
        target_compile_definitions(asio_full_mcp_header_check PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
endif()

# 4. Test binary
#    A minimal, self-registering test framework (tests/support/test_framework.hpp):
#    unit tests for the registries, coordinators and dispatcher, plus
#    integration tests that run real servers on loopback ports. Links the
#    core with the demo plugins: some core tests use the plugins linked into
#    the binary. Core tests may include internal headers (src/).
if(ASIO_FULL_MCP_BUILD_TESTS)
enable_testing()

add_executable(mcp_server_tests
    tests/core/test_shutdown_coordinator.cpp
    tests/core/test_session_manager.cpp
    tests/core/test_tool_registry.cpp
    tests/core/test_typed_args.cpp
    tests/core/test_tool_middleware.cpp
    tests/core/test_tool_handle.cpp
    tests/core/test_resource_registry.cpp
    tests/core/test_prompt_registry.cpp
    tests/core/test_notification_hub.cpp
    tests/core/test_plugin_registry.cpp
    tests/core/test_dispatcher.cpp
    tests/core/test_completion.cpp
    tests/core/test_request_context.cpp
    tests/core/test_schema_validation.cpp
    tests/core/test_rpc_session.cpp
    tests/core/test_rate_limiter.cpp
    tests/core/test_http_routes.cpp
    tests/core/test_cookies.cpp
    tests/core/test_http_response.cpp
    tests/core/test_static_files.cpp
    tests/core/test_mcp_auth.cpp
    tests/core/test_integration_http.cpp
    tests/core/test_integration_ws.cpp
    tests/core/test_app_websocket.cpp
    tests/core/test_stats.cpp
    tests/core/test_oauth_protocol.cpp
    tests/core/test_oauth_pages.cpp
    tests/core/test_oauth_server.cpp
    tests/core/test_oauth_cimd.cpp
    tests/core/test_elicitation.cpp
    tests/core/test_stateless_http.cpp
    tests/core/test_subscriptions.cpp
    tests/core/test_meta_validation.cpp
    tests/core/test_mrtr.cpp
    tests/core/test_mixed_revisions.cpp
    tests/core/test_server_identity.cpp
    tests/core/test_run_server.cpp
    tests/core/test_host_validation.cpp
    tests/core/test_progress.cpp
    tests/core/test_logging.cpp
    tests/core/test_access_tokens.cpp
)
target_link_libraries(mcp_server_tests PRIVATE
    asio_full_mcp::testing mcp_internal_deps mcp_core mcp_example_plugins)

add_test(NAME mcp_server_unit_tests COMMAND mcp_server_tests)

# The conformance fixture plugin's own tests: a separate binary that links
# only the core and that plugin, so its fixtures never show up in the core
# tests' registries. Built like an application's plugin tests
# (asio_full_mcp_add_test(): public API + asio_full_mcp::testing only).
asio_full_mcp_add_test(mcp_conformance_tests PLUGINS mcp_conformance_plugin
    SOURCES examples/conformance_server/tests/test_conformance_plugin.cpp)
add_test(NAME mcp_conformance_unit_tests COMMAND mcp_conformance_tests)
endif()

# 5. Install + export: the CMake package asio-full-mcp
#
#      cmake --install build --prefix <prefix>
#
#    installs lib/libasio_full_mcp_core.a, lib/libasio_full_mcp_testing.a,
#    include/asio_full_mcp/ (with testing/) and lib/cmake/asio-full-mcp/
#    (asio-full-mcpConfig.cmake, the version file, the exported targets
#    asio_full_mcp::core and asio_full_mcp::testing and the helpers
#    AsioFullMcpHelpers.cmake). The core has no main(): every server brings
#    its own main.cpp; asio_full_mcp::testing brings the test runner's
#    main(). With the default fetched
#    dependencies, the Boost subset and nlohmann/json are installed into the
#    same prefix too (see section 1), so find_package(asio-full-mcp) needs
#    nothing but OpenSSL from the system. Binaries are not installed.
if(ASIO_FULL_MCP_INSTALL)
    include(CMakePackageConfigHelpers)
    set(ASIO_FULL_MCP_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/asio-full-mcp)

    install(TARGETS asio_full_mcp_core asio_full_mcp_testing
        EXPORT asio-full-mcpTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(DIRECTORY include/asio_full_mcp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        FILES_MATCHING PATTERN "*.hpp"
    )
    install(FILES ${ASIO_FULL_MCP_GENERATED_INCLUDE}/asio_full_mcp/version.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/asio_full_mcp
    )
    install(EXPORT asio-full-mcpTargets
        NAMESPACE asio_full_mcp::
        DESTINATION ${ASIO_FULL_MCP_CMAKE_DIR}
    )

    # Boost COMPONENTS for the package's find_dependency(Boost ...)
    set(ASIO_FULL_MCP_BOOST_FIND_COMPONENTS "")
    if(ASIO_FULL_MCP_BOOST_COMPONENTS)
        list(JOIN ASIO_FULL_MCP_BOOST_COMPONENTS " " components)
        set(ASIO_FULL_MCP_BOOST_FIND_COMPONENTS "COMPONENTS ${components}")
    endif()
    configure_package_config_file(
        cmake/asio-full-mcpConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/asio-full-mcpConfig.cmake
        INSTALL_DESTINATION ${ASIO_FULL_MCP_CMAKE_DIR}
    )
    # 0.x: a minor release may break the API (SemVer), so only the same
    # major.minor is compatible; switch to SameMajorVersion from 1.0.0 on.
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/asio-full-mcpConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMinorVersion
    )
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/asio-full-mcpConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/asio-full-mcpConfigVersion.cmake
        cmake/AsioFullMcpHelpers.cmake
        DESTINATION ${ASIO_FULL_MCP_CMAKE_DIR}
    )
    # Apache-2.0: the licence text and NOTICE travel with every installed copy.
    install(FILES LICENSE NOTICE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/asio-full-mcp)
endif()

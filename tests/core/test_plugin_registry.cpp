// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/plugin_registry.hpp"
#include "asio_full_mcp/server_state.hpp"

// NOTE: PluginRegistry::instance() is a process-wide singleton also used
// by the real plugin .cpp files (via REGISTER_MCP_PLUGIN) when they are
// linked into a binary. The unit test binary intentionally does NOT link
// those plugin files, so instance() here only contains whatever this test
// file registers, in isolation.

TEST_CASE("PluginRegistry apply_all invokes every registered plugin exactly once") {
    // IMPORTANT: PluginRegistry::instance() is a process-wide singleton
    // shared with other test files (e.g. integration tests, which also
    // call apply_all() against it). Any plugin registered here persists
    // for the lifetime of the test binary, so the captured counter must
    // be heap-allocated (not a stack local) to avoid leaving a dangling
    // reference behind that later apply_all() calls would invoke.
    auto call_count = std::make_shared<int>(0);

    PluginRegistry::instance().register_plugin(
        "test_plugin_a",
        [call_count](McpServerState&) { ++(*call_count); }
    );
    PluginRegistry::instance().register_plugin(
        "test_plugin_b",
        [call_count](McpServerState&) { ++(*call_count); }
    );

    std::size_t count_before = PluginRegistry::instance().plugin_count();
    REQUIRE(count_before >= 2u);

    McpServerState state;
    PluginRegistry::instance().apply_all(state);

    REQUIRE_EQ(*call_count, 2);
}


TEST_CASE("PluginRegistry plugin can register a tool onto the given state") {
    PluginRegistry::instance().register_plugin(
        "test_plugin_registers_tool",
        [](McpServerState& state) {
            state.tools.register_tool({
                .name = "plugin_tool",
                .description = "Registered via a test plugin",
                .input_schema = json::object(),
                .handler = nullptr
            });
        }
    );

    McpServerState state;
    PluginRegistry::instance().apply_all(state);

    REQUIRE(state.tools.find_tool("plugin_tool") != nullptr);
}

// Disabling plugins by name (MCP_DISABLED_PLUGINS).

TEST_CASE("PluginRegistry::parse_list trims and skips empties") {
    auto v = PluginRegistry::parse_list(" multiply, ,slow_countdown ,");
    REQUIRE_EQ(v.size(), 2u);
    REQUIRE_EQ(v[0], std::string("multiply"));
    REQUIRE_EQ(v[1], std::string("slow_countdown"));
    REQUIRE(PluginRegistry::parse_list(nullptr).empty());
}

TEST_CASE("PluginRegistry apply_enabled skips plugins by their registered name") {
    McpServerState all;
    REQUIRE(PluginRegistry::instance().apply_enabled(all, {}).empty());
    const auto all_tools = all.tools.list_tools_json().size();
    REQUIRE(all.tools.find_tool("multiply") != nullptr);

    McpServerState some;
    auto skipped = PluginRegistry::instance().apply_enabled(some, {"multiply", "slow_countdown"});
    REQUIRE(some.tools.find_tool("multiply") == nullptr);
    REQUIRE(some.tools.find_tool("slow_countdown") == nullptr);
    REQUIRE_EQ(some.tools.list_tools_json().size(), all_tools - 2);
    const std::vector<std::string> expected = {"multiply", "slow_countdown"};
    REQUIRE_EQ(skipped, expected);
}

TEST_CASE("PluginRegistry apply_enabled matches exact names only; unknown names are ignored") {
    McpServerState all;
    PluginRegistry::instance().apply_enabled(all, {});
    const auto all_tools = all.tools.list_tools_json().size();

    // Function names, the old "_tool" names, other case and prefixes match
    // nothing: every plugin still runs and nothing is reported as skipped.
    McpServerState state;
    auto skipped = PluginRegistry::instance().apply_enabled(
        state, {"register_multiply_tool", "multiply_tool", "Multiply", "multi", "no_such_plugin"});
    REQUIRE(skipped.empty());
    REQUIRE(state.tools.find_tool("multiply") != nullptr);
    REQUIRE_EQ(state.tools.list_tools_json().size(), all_tools);
}

TEST_CASE("REGISTER_MCP_PLUGIN registers the bundled plugins under their given names") {
    const std::vector<std::string> names = {"multiply", "slow_countdown", "greet_me",
                                            "oauth_demo", "server_resources", "service_logs"};
    McpServerState state;
    auto skipped = PluginRegistry::instance().apply_enabled(state, names);
    for (const auto& name : names) {
        REQUIRE(std::find(skipped.begin(), skipped.end(), name) != skipped.end());
    }
    REQUIRE(state.tools.find_tool("multiply") == nullptr);
    REQUIRE(state.tools.find_tool("greet_me") == nullptr);
}

// Explicit registration (asio_full_mcp::add_plugin), the fallback for
// plugins in static libraries. The plugins below only count their calls
// (no tools): they stay in the process-wide registry and run for every
// later server the tests build.

TEST_CASE("add_plugin registers a plugin that runs and can be disabled by its name") {
    auto calls = std::make_shared<int>(0);
    REQUIRE(asio_full_mcp::add_plugin("test_explicit_plugin", [calls](McpServerState&) { ++(*calls); }));

    McpServerState enabled;
    PluginRegistry::instance().apply_enabled(enabled, {});
    REQUIRE_EQ(*calls, 1);

    McpServerState disabled;
    auto skipped = PluginRegistry::instance().apply_enabled(
        disabled, PluginRegistry::parse_list("multiply,test_explicit_plugin"));
    REQUIRE_EQ(*calls, 1);
    REQUIRE(std::find(skipped.begin(), skipped.end(), "test_explicit_plugin") != skipped.end());

    // Exact name match, like REGISTER_MCP_PLUGIN.
    McpServerState prefix;
    PluginRegistry::instance().apply_enabled(prefix, {"test_explicit", "Test_explicit_plugin"});
    REQUIRE_EQ(*calls, 2);
}

TEST_CASE("add_plugin keeps the first registration of a name and ignores later ones") {
    auto first = std::make_shared<int>(0);
    auto second = std::make_shared<int>(0);
    const auto count_before = PluginRegistry::instance().plugin_count();
    REQUIRE(asio_full_mcp::add_plugin("test_duplicate_plugin", [first](McpServerState&) { ++(*first); }));
    REQUIRE_FALSE(asio_full_mcp::add_plugin("test_duplicate_plugin", [second](McpServerState&) { ++(*second); }));
    REQUIRE_FALSE(PluginRegistry::instance().register_plugin(
        "test_duplicate_plugin", [second](McpServerState&) { ++(*second); }));
    REQUIRE_EQ(PluginRegistry::instance().plugin_count(), count_before + 1);

    McpServerState state;
    PluginRegistry::instance().apply_all(state);
    REQUIRE_EQ(*first, 1);
    REQUIRE_EQ(*second, 0);
}

TEST_CASE("add_plugin for a name REGISTER_MCP_PLUGIN already registered is a no-op") {
    // "multiply" registers itself from its static initializer (linked into
    // the test binary); an explicit call for the same plugin must not run a
    // second copy (a plugin may offer both ways).
    auto calls = std::make_shared<int>(0);
    REQUIRE_FALSE(asio_full_mcp::add_plugin("multiply", [calls](McpServerState&) { ++(*calls); }));

    McpServerState state;
    PluginRegistry::instance().apply_enabled(state, {});
    REQUIRE_EQ(*calls, 0);
    REQUIRE(state.tools.find_tool("multiply") != nullptr);
}

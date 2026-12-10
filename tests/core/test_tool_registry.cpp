// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/tool_registry.hpp"
#include "asio_full_mcp/shutdown_coordinator.hpp"

TEST_CASE("ToolRegistry starts empty") {
    ToolRegistry reg;
    REQUIRE_EQ(reg.list_tools_json().size(), 0u);
    REQUIRE(reg.find_tool("missing") == nullptr);
}

TEST_CASE("ToolRegistry register_tool makes it findable and listed") {
    ToolRegistry reg;
    reg.register_tool({
        .name = "echo",
        .description = "Echoes input",
        .input_schema = json::object(),
        .handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result("ok");
        }
    });

    const ToolDefinition* def = reg.find_tool("echo");
    REQUIRE(def != nullptr);
    REQUIRE_EQ(def->name, std::string("echo"));

    json list = reg.list_tools_json();
    REQUIRE_EQ(list.size(), 1u);
    REQUIRE_EQ(list[0]["name"].get<std::string>(), std::string("echo"));
}

TEST_CASE("ToolRegistry register_tool with duplicate name overwrites but keeps single listing") {
    ToolRegistry reg;
    reg.register_tool({.name = "dup", .description = "first", .input_schema = json::object(), .handler = nullptr});
    reg.register_tool({.name = "dup", .description = "second", .input_schema = json::object(), .handler = nullptr});

    REQUIRE_EQ(reg.list_tools_json().size(), 1u);
    REQUIRE_EQ(reg.find_tool("dup")->description, std::string("second"));
}

TEST_CASE("ToolRegistry remove_tool removes it and reports success once") {
    ToolRegistry reg;
    reg.register_tool({.name = "temp", .description = "desc", .input_schema = json::object(), .handler = nullptr});
    REQUIRE(reg.find_tool("temp") != nullptr);

    REQUIRE(reg.remove_tool("temp"));
    REQUIRE(reg.find_tool("temp") == nullptr);
    REQUIRE_EQ(reg.list_tools_json().size(), 0u);

    REQUIRE_FALSE(reg.remove_tool("temp"));
}

TEST_CASE("ToolRegistry invokes change callback on register and remove") {
    ToolRegistry reg;
    int change_count = 0;
    reg.set_change_callback([&]() { ++change_count; });

    reg.register_tool({.name = "a", .description = "desc", .input_schema = json::object(), .handler = nullptr});
    REQUIRE_EQ(change_count, 1);

    reg.register_tool({.name = "b", .description = "desc", .input_schema = json::object(), .handler = nullptr});
    REQUIRE_EQ(change_count, 2);

    reg.remove_tool("a");
    REQUIRE_EQ(change_count, 3);

    // Removing a non-existent tool should not fire the callback again.
    reg.remove_tool("nonexistent");
    REQUIRE_EQ(change_count, 3);
}

TEST_CASE("ToolRegistry::make_text_result builds expected MCP content shape") {
    json res = ToolRegistry::make_text_result("hello");
    REQUIRE_FALSE(res.contains("isError"));
    REQUIRE_EQ(res["content"][0]["type"].get<std::string>(), std::string("text"));
    REQUIRE_EQ(res["content"][0]["text"].get<std::string>(), std::string("hello"));

    json err = ToolRegistry::make_text_result("bad", true);
    REQUIRE(err["isError"].get<bool>());
}

TEST_CASE("ToolContext reflects shutdown state from ShutdownCoordinator") {
    ShutdownCoordinator sc;
    ToolContext ctx(json(1), sc);
    REQUIRE_FALSE(ctx.is_shutting_down());

    sc.initiate_shutdown();
    REQUIRE(ctx.is_shutting_down());
}

TEST_CASE("ToolRegistry: annotations and title in tools/list, only when set") {
    auto handler = [](const json&, const ToolContext&) -> net::awaitable<json> {
        co_return ToolRegistry::make_text_result("ok");
    };
    ToolRegistry reg;
    reg.register_tool({.name = "plain", .description = "No hints", .input_schema = json::object(), .handler = handler});
    reg.register_tool({.name = "reader", .description = "Reads", .input_schema = json::object(), .handler = handler,
                       .annotations = {.title = "Reader", .read_only = true, .destructive = std::nullopt, .idempotent = std::nullopt, .open_world = false}});
    json list = reg.list_tools_json();
    REQUIRE_FALSE(list[0].contains("annotations"));
    REQUIRE_FALSE(list[0].contains("title"));
    REQUIRE_EQ(list[1]["title"].get<std::string>(), std::string("Reader"));
    const json& a = list[1]["annotations"];
    REQUIRE_EQ(a["title"].get<std::string>(), std::string("Reader"));
    REQUIRE(a["readOnlyHint"].get<bool>());
    REQUIRE_FALSE(a["openWorldHint"].get<bool>());
    REQUIRE_FALSE(a.contains("destructiveHint"));  // unset hints are left out
    REQUIRE_FALSE(a.contains("idempotentHint"));
}

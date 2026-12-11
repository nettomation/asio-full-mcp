// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_env.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"

#include <thread>

// ToolHandle (register_tool()'s return value): server-wide enable(),
// disable() and remove() at runtime, list_changed only on real changes,
// thread safety, and calls already running when their tool goes away.

namespace {

using asio_full_mcp::testing::dispatch;

ToolDefinition text_tool(const std::string& name, std::string text = "ok") {
    return ToolDefinition{
        .name = name,
        .description = "Returns a fixed text",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [text](const json&, const ToolContext&) -> net::awaitable<json> {
            co_return ToolRegistry::make_text_result(text);
        }};
}

std::vector<std::string> listed(const ToolRegistry& reg) {
    std::vector<std::string> out;
    for (const auto& t : reg.list_tools_json()) out.push_back(t["name"].get<std::string>());
    return out;
}

json rpc(int id, const std::string& method, json params = json::object()) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

json call(int id, const std::string& name, json args = json::object()) {
    return rpc(id, "tools/call", {{"name", name}, {"arguments", std::move(args)}});
}

bool listed_by_server(const McpServerState& state, const std::string& name) {
    json res = dispatch(state, rpc(1, "tools/list"));
    for (const auto& t : res["result"]["tools"]) {
        if (t["name"].get<std::string>() == name) return true;
    }
    return false;
}

}  // namespace

TEST_CASE("ToolHandle: disable hides the tool from tools/list and tools/call answers Unknown tool; enable restores it") {
    auto state = asio_full_mcp::testing::make_server();
    ToolHandle handle = state->tools.register_tool(text_tool("handle_probe", "probe ran"));
    REQUIRE_EQ(handle.name(), std::string("handle_probe"));
    REQUIRE(handle.enabled());
    REQUIRE(listed_by_server(*state, "handle_probe"));

    REQUIRE(handle.disable());
    REQUIRE_FALSE(handle.enabled());
    REQUIRE_FALSE(listed_by_server(*state, "handle_probe"));
    REQUIRE(state->tools.find_tool("handle_probe") == nullptr);
    json rejected = dispatch(*state, call(2, "handle_probe"));
    REQUIRE_EQ(rejected["error"]["code"].get<int>(), -32602);
    REQUIRE_EQ(rejected["error"]["message"].get<std::string>(), std::string("Unknown tool: handle_probe"));
    // Exactly what a never-registered name gets.
    json unknown = dispatch(*state, call(2, "never_registered"));
    REQUIRE_EQ(unknown["error"]["code"].get<int>(), -32602);

    REQUIRE(handle.enable());
    REQUIRE(handle.enabled());
    REQUIRE(listed_by_server(*state, "handle_probe"));
    json ran = dispatch(*state, call(3, "handle_probe"));
    REQUIRE_EQ(ran["result"]["content"][0]["text"].get<std::string>(), std::string("probe ran"));
}

TEST_CASE("ToolHandle: a disabled tool keeps its place in the list order") {
    ToolRegistry reg;
    reg.register_tool(text_tool("a"));
    ToolHandle b = reg.register_tool(text_tool("b"));
    reg.register_tool(text_tool("c"));
    b.disable();
    REQUIRE(listed(reg) == std::vector<std::string>({"a", "c"}));
    b.enable();
    REQUIRE(listed(reg) == std::vector<std::string>({"a", "b", "c"}));
}

TEST_CASE("ToolHandle: list_changed fires once per real change, never for a no-op") {
    ToolRegistry reg;
    int changes = 0;
    reg.set_change_callback([&] { ++changes; });
    ToolHandle h = reg.register_tool(text_tool("t"));
    REQUIRE_EQ(changes, 1);

    REQUIRE_FALSE(h.enable());  // already enabled
    REQUIRE_EQ(changes, 1);
    REQUIRE(h.disable());
    REQUIRE_EQ(changes, 2);
    REQUIRE_FALSE(h.disable());  // already disabled
    REQUIRE_EQ(changes, 2);
    REQUIRE(h.enable());
    REQUIRE_EQ(changes, 3);

    // Removing a disabled tool changes nothing clients can see.
    REQUIRE(h.disable());
    REQUIRE_EQ(changes, 4);
    REQUIRE(h.remove());
    REQUIRE_EQ(changes, 4);
    REQUIRE_FALSE(h.remove());
    REQUIRE_FALSE(h.enable());
    REQUIRE_EQ(changes, 4);

    // Removing an enabled one does.
    ToolHandle g = reg.register_tool(text_tool("g"));
    REQUIRE_EQ(changes, 5);
    REQUIRE(g.remove());
    REQUIRE_EQ(changes, 6);
}

TEST_CASE("ToolHandle: remove() unregisters; the name can be registered again and the old handle no longer acts") {
    ToolRegistry reg;
    ToolHandle old_handle = reg.register_tool(text_tool("reused", "first"));
    REQUIRE(old_handle.remove());
    REQUIRE(reg.find_tool("reused") == nullptr);
    REQUIRE(listed(reg).empty());
    REQUIRE_FALSE(old_handle.enabled());

    ToolHandle new_handle = reg.register_tool(text_tool("reused", "second"));
    REQUIRE(new_handle.enabled());
    REQUIRE_FALSE(old_handle.enabled());
    REQUIRE_FALSE(old_handle.disable());
    REQUIRE_FALSE(old_handle.remove());
    REQUIRE(reg.find_tool("reused") != nullptr);
    REQUIRE(new_handle.disable());
    REQUIRE_FALSE(old_handle.enable());
    REQUIRE(reg.find_tool("reused") == nullptr);

    // Registering the same name again replaces it, enabled, with a new handle.
    ToolHandle third = reg.register_tool(text_tool("reused", "third"));
    REQUIRE(third.enabled());
    REQUIRE_FALSE(new_handle.enabled());
    REQUIRE(listed(reg) == std::vector<std::string>({"reused"}));

    // remove_tool() by name works whatever the state.
    REQUIRE(third.disable());
    REQUIRE(reg.remove_tool("reused"));
    REQUIRE_FALSE(third.enabled());
}

TEST_CASE("ToolHandle: safe no-op after the registry is gone, and when default-constructed") {
    auto reg = std::make_unique<ToolRegistry>();
    ToolHandle h = reg->register_tool(text_tool("short_lived"));
    ToolHandle copy = h;
    REQUIRE(copy.enabled());
    reg.reset();
    REQUIRE_FALSE(h.enabled());
    REQUIRE_FALSE(h.enable());
    REQUIRE_FALSE(h.disable());
    REQUIRE_FALSE(copy.remove());
    REQUIRE_EQ(h.name(), std::string("short_lived"));

    ToolHandle empty;
    REQUIRE(empty.name().empty());
    REQUIRE_FALSE(empty.enabled());
    REQUIRE_FALSE(empty.disable());
    REQUIRE_FALSE(empty.remove());
}

TEST_CASE("ToolHandle: enable/disable from another thread while tools/list and lookups run") {
    ToolRegistry reg;
    std::atomic<int> changes{0};
    reg.set_change_callback([&] { changes.fetch_add(1); });
    reg.register_tool(text_tool("first"));
    ToolHandle toggled = reg.register_tool(text_tool("toggled"));
    reg.register_tool(text_tool("last"));
    changes = 0;

    constexpr int kRounds = 2000;
    std::atomic<int> real_changes{0};
    std::thread switcher([&] {
        for (int i = 0; i < kRounds; ++i) {
            real_changes += toggled.disable() ? 1 : 0;
            real_changes += toggled.enable() ? 1 : 0;
        }
    });
    // A second switcher racing the first: no change may be counted twice.
    std::thread rival([&] {
        for (int i = 0; i < kRounds; ++i) real_changes += toggled.disable() ? 1 : 0;
    });
    bool consistent = true;
    for (int i = 0; i < kRounds; ++i) {
        const auto names = listed(reg);
        consistent = consistent && (names == std::vector<std::string>({"first", "toggled", "last"}) ||
                                    names == std::vector<std::string>({"first", "last"}));
        if (auto def = reg.find_tool("toggled")) consistent = consistent && def->name == "toggled";
    }
    switcher.join();
    rival.join();
    REQUIRE(consistent);
    REQUIRE_EQ(changes.load(), real_changes.load());
    REQUIRE(real_changes.load() >= 2 * kRounds);
}

TEST_CASE("ToolHandle: a call running when its tool is removed finishes normally") {
    auto state = asio_full_mcp::testing::make_server();
    auto self = std::make_shared<ToolHandle>();
    *self = state->tools.register_tool({
        .name = "removes_itself",
        .description = "Removes its own tool, then keeps running",
        .input_schema = {{"type", "object"}, {"properties", json::object()}},
        .handler = [self, tail = std::string(200, 'x')](const json&, const ToolContext&) -> net::awaitable<json> {
            const bool removed = self->remove();
            net::steady_timer timer(co_await net::this_coro::executor, std::chrono::milliseconds(5));
            co_await timer.async_wait(net::use_awaitable);
            // The handler (and its captures) must still be alive here.
            co_return ToolRegistry::make_text_result(std::string(removed ? "removed, " : "not removed, ") +
                                                     std::to_string(tail.size()));
        }});
    json first = dispatch(*state, call(1, "removes_itself"));
    REQUIRE_EQ(first["result"]["content"][0]["text"].get<std::string>(), std::string("removed, 200"));
    json second = dispatch(*state, call(2, "removes_itself"));
    REQUIRE_EQ(second["error"]["code"].get<int>(), -32602);
}

TEST_CASE("ToolHandle: feature_switch example plugin switches beta_report off and on") {
    asio_full_mcp::testing::set_env("FEATURE_SWITCH_DEMO", "1");
    auto state = asio_full_mcp::testing::make_server();
    asio_full_mcp::testing::unset_env("FEATURE_SWITCH_DEMO");
    REQUIRE(listed_by_server(*state, "beta_report"));

    json off = dispatch(*state, call(1, "set_beta_report", {{"enabled", false}}));
    REQUIRE_EQ(off["result"]["content"][0]["text"].get<std::string>(), std::string("beta_report is off"));
    REQUIRE_FALSE(listed_by_server(*state, "beta_report"));
    REQUIRE_EQ(dispatch(*state, call(2, "beta_report"))["error"]["code"].get<int>(), -32602);
    json again = dispatch(*state, call(3, "set_beta_report", {{"enabled", false}}));
    REQUIRE_EQ(again["result"]["content"][0]["text"].get<std::string>(), std::string("beta_report is off (unchanged)"));

    dispatch(*state, call(4, "set_beta_report", {{"enabled", true}}));
    json ran = dispatch(*state, call(5, "beta_report"));
    REQUIRE_EQ(ran["result"]["content"][0]["text"].get<std::string>(), std::string("Beta report: all good."));

    // Not registered without the variable.
    auto plain = asio_full_mcp::testing::make_server();
    REQUIRE(plain->tools.find_tool("beta_report") == nullptr);
}

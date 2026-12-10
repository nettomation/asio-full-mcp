// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/prompt_registry.hpp"

template <typename T>
static T run_awaitable(net::awaitable<T> aw) {
    net::io_context ioc;
    std::optional<T> result;
    net::co_spawn(ioc, std::move(aw), [&](std::exception_ptr ep, T value) {
        if (ep) std::rethrow_exception(ep);
        result = std::move(value);
    });
    ioc.run();
    return std::move(*result);
}

TEST_CASE("PromptRegistry starts empty") {
    PromptRegistry reg;
    REQUIRE_EQ(reg.list_prompts_json().size(), 0u);
    REQUIRE(reg.find_prompt("missing") == nullptr);
}

TEST_CASE("PromptRegistry register_prompt makes it findable and listed with arguments") {
    PromptRegistry reg;
    reg.register_prompt({
        .name = "greet",
        .description = "Greets a user",
        .arguments = { {.name = "name", .description = "User's name", .required = true} },
        .handler = [](const PromptArgumentsMap& args, const ToolContext&) -> net::awaitable<PromptResult> {
            PromptResult result;
            result.messages.push_back(PromptMessage::user_text("Hello, " + args.at("name")));
            co_return result;
        }
    });

    const PromptDefinition* def = reg.find_prompt("greet");
    REQUIRE(def != nullptr);
    REQUIRE_EQ(def->arguments.size(), 1u);
    REQUIRE(def->arguments[0].required);

    json list = reg.list_prompts_json();
    REQUIRE_EQ(list.size(), 1u);
    REQUIRE_EQ(list[0]["arguments"][0]["name"].get<std::string>(), std::string("name"));
}

TEST_CASE("PromptRegistry handler produces expected message content") {
    PromptRegistry reg;
    reg.register_prompt({
        .name = "greet",
        .description = "Greets a user",
        .arguments = { {.name = "name", .description = "User's name", .required = true} },
        .handler = [](const PromptArgumentsMap& args, const ToolContext&) -> net::awaitable<PromptResult> {
            PromptResult result;
            result.messages.push_back(PromptMessage::user_text("Hello, " + args.at("name")));
            co_return result;
        }
    });

    PromptArgumentsMap args;
    args["name"] = "Ada";

    ShutdownCoordinator shutdown;
    ToolContext ctx(1, shutdown);
    PromptResult result = run_awaitable(reg.find_prompt("greet")->handler(args, ctx));
    REQUIRE_EQ(result.messages.size(), 1u);

    json j = result.to_json();
    REQUIRE_EQ(j["messages"][0]["role"].get<std::string>(), std::string("user"));
    REQUIRE_EQ(j["messages"][0]["content"]["text"].get<std::string>(), std::string("Hello, Ada"));
}

TEST_CASE("PromptRegistry remove_prompt removes it and reports success once") {
    PromptRegistry reg;
    reg.register_prompt({.name = "temp", .description = "desc", .arguments = {}, .handler = nullptr});
    REQUIRE(reg.find_prompt("temp") != nullptr);

    REQUIRE(reg.remove_prompt("temp"));
    REQUIRE(reg.find_prompt("temp") == nullptr);
    REQUIRE_FALSE(reg.remove_prompt("temp"));
}

TEST_CASE("PromptRegistry invokes change callback on register and remove") {
    PromptRegistry reg;
    int change_count = 0;
    reg.set_change_callback([&]() { ++change_count; });

    reg.register_prompt({.name = "p1", .description = "desc", .arguments = {}, .handler = nullptr});
    REQUIRE_EQ(change_count, 1);

    reg.remove_prompt("p1");
    REQUIRE_EQ(change_count, 2);
}

TEST_CASE("PromptResult::to_json omits description when empty") {
    PromptResult result;
    json j = result.to_json();
    REQUIRE_FALSE(j.contains("description"));

    result.description = "Something";
    json j2 = result.to_json();
    REQUIRE(j2.contains("description"));
}

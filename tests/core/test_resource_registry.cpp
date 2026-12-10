// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/resource_registry.hpp"

// Helper: synchronously runs a net::awaitable<T> to completion on a
// private io_context, for use in non-coroutine test bodies.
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

TEST_CASE("ResourceRegistry starts with no resources or templates") {
    ResourceRegistry reg;
    REQUIRE_EQ(reg.list_resources_json().size(), 0u);
    REQUIRE_EQ(reg.list_templates_json().size(), 0u);
}

TEST_CASE("ResourceRegistry static resource is listed and readable") {
    ResourceRegistry reg;
    reg.register_resource({
        .uri = "config://test",
        .name = "Test Resource",
        .description = "A test resource",
        .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "text/plain", "hello world");
        }
    });

    json list = reg.list_resources_json();
    REQUIRE_EQ(list.size(), 1u);
    REQUIRE_EQ(list[0]["uri"].get<std::string>(), std::string("config://test"));

    auto content = run_awaitable(reg.read("config://test"));
    REQUIRE(content.has_value());
    REQUIRE_EQ(content->text, std::string("hello world"));
}

TEST_CASE("ResourceRegistry read returns nullopt for unknown uri") {
    ResourceRegistry reg;
    auto content = run_awaitable(reg.read("missing://nothing"));
    REQUIRE_FALSE(content.has_value());
}

TEST_CASE("ResourceRegistry remove_resource removes it and reports success once") {
    ResourceRegistry reg;
    reg.register_resource({
        .uri = "config://temp", .name = "Temp", .description = "desc", .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "text/plain", "x");
        }
    });
    REQUIRE_EQ(reg.list_resources_json().size(), 1u);

    REQUIRE(reg.remove_resource("config://temp"));
    REQUIRE_EQ(reg.list_resources_json().size(), 0u);
    REQUIRE_FALSE(reg.remove_resource("config://temp"));
}

TEST_CASE("ResourceRegistry template matches single variable and extracts it") {
    ResourceRegistry reg;
    reg.register_template({
        .uri_template = "logs://service/{service_name}",
        .name = "Service Logs",
        .description = "desc",
        .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables& vars) -> net::awaitable<std::optional<ResourceContent>> {
            auto it = vars.find("service_name");
            std::string service = (it != vars.end()) ? it->second : "unknown";
            co_return ResourceContent::from_text(uri, "text/plain", "service=" + service);
        }
    });

    auto content = run_awaitable(reg.read("logs://service/auth-api"));
    REQUIRE(content.has_value());
    REQUIRE_EQ(content->text, std::string("service=auth-api"));
}

TEST_CASE("ResourceRegistry template does not match a differently-shaped uri") {
    ResourceRegistry reg;
    reg.register_template({
        .uri_template = "logs://service/{service_name}",
        .name = "Service Logs",
        .description = "desc",
        .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "text/plain", "x");
        }
    });

    auto content = run_awaitable(reg.read("logs://other/thing/extra"));
    REQUIRE_FALSE(content.has_value());
}

TEST_CASE("ResourceRegistry list_templates_json reflects registered templates") {
    ResourceRegistry reg;
    reg.register_template({
        .uri_template = "items://{item_id}", .name = "Item", .description = "desc", .mime_type = "application/json",
        .reader = [](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "application/json", "{}");
        }
    });

    json templates = reg.list_templates_json();
    REQUIRE_EQ(templates.size(), 1u);
    REQUIRE_EQ(templates[0]["uriTemplate"].get<std::string>(), std::string("items://{item_id}"));
}

TEST_CASE("ResourceRegistry invokes change callback on register/remove/template") {
    ResourceRegistry reg;
    int change_count = 0;
    reg.set_change_callback([&]() { ++change_count; });

    reg.register_resource({
        .uri = "a://b", .name = "A", .description = "desc", .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "text/plain", "x");
        }
    });
    REQUIRE_EQ(change_count, 1);

    reg.register_template({
        .uri_template = "c://{id}", .name = "C", .description = "desc", .mime_type = "text/plain",
        .reader = [](const std::string& uri, const ResourceVariables&) -> net::awaitable<std::optional<ResourceContent>> {
            co_return ResourceContent::from_text(uri, "text/plain", "x");
        }
    });
    REQUIRE_EQ(change_count, 2);

    reg.remove_resource("a://b");
    REQUIRE_EQ(change_count, 3);
}

TEST_CASE("ResourceContent::from_blob populates blob field instead of text") {
    ResourceContent rc = ResourceContent::from_blob("x://y", "application/octet-stream", "QUJD");
    json j = rc.to_json();
    REQUIRE(j.contains("blob"));
    REQUIRE_FALSE(j.contains("text"));
    REQUIRE_EQ(j["blob"].get<std::string>(), std::string("QUJD"));
}

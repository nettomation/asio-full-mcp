// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "schema_validation.hpp"

// validate_tool_arguments(): the check the dispatcher runs on every tool
// call's arguments against the tool's inputSchema.

TEST_CASE("validate_tool_arguments: supported keywords") {
    const json schema = {
        {"type", "object"},
        {"properties", {
            {"n", {{"type", "integer"}, {"minimum", 1}}},
            {"x", {{"type", "number"}, {"maximum", 2.5}}},
            {"mode", {{"type", "string"}, {"enum", {"a", "b"}}}},
            {"opt", {{"type", {"string", "null"}}}},
            {"inner", {{"type", "object"}, {"required", {"k"}}, {"properties", {{"k", {{"type", "boolean"}}}}}}}
        }},
        {"required", {"n"}}
    };
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}}, schema), std::string(""));
    REQUIRE_EQ(validate_tool_arguments({{"n", 2.0}}, schema), std::string(""));  // integral float is an integer
    REQUIRE_EQ(validate_tool_arguments({{"n", 1.5}}, schema), std::string("'n' must be an integer."));
    REQUIRE_EQ(validate_tool_arguments({{"n", 0}}, schema), std::string("'n' must be at least 1."));
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}, {"x", 3}}, schema), std::string("'x' must be at most 2.5."));
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}, {"mode", "c"}}, schema), std::string(R"('mode' must be one of ["a","b"].)"));
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}, {"opt", nullptr}}, schema), std::string(""));
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}, {"opt", 5}}, schema), std::string("'opt' has the wrong type."));
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}, {"inner", json::object()}}, schema), std::string("'inner.k' is required."));
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}, {"inner", {{"k", 1}}}}, schema), std::string("'inner.k' must be true or false."));
    REQUIRE_EQ(validate_tool_arguments(json::object(), schema), std::string("'n' is required."));
    // Unknown keywords and extra arguments are accepted.
    REQUIRE_EQ(validate_tool_arguments({{"n", 1}, {"extra", 1}}, {{"type", "object"}, {"format", "x"}}), std::string(""));
}

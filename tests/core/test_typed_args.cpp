// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/schema.hpp"
#include "asio_full_mcp/server_state.hpp"
#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/testing/test_helpers.hpp"
#include "asio_full_mcp/typed_args.hpp"

#include <boost/describe/class.hpp>

// The schema builder (schema.hpp) and typed tool arguments (typed_args.hpp).

namespace schema = asio_full_mcp::schema;

namespace {

struct Point {
    int x = 0;
    int y = 0;
};
ASIO_FULL_MCP_ARGS(Point, (x, "X coordinate"), (y, ""))

struct DrawArgs {
    std::string label;
    bool filled = false;
    double scale = 1.0;
    unsigned count = 0;
    std::optional<std::string> color;
    std::vector<double> weights;
    Point origin;
    std::optional<std::vector<Point>> path;
    int level = 0;
};
ASIO_FULL_MCP_ARGS(DrawArgs,
                   (label, "Text to draw"),
                   (filled, "Fill the shape"),
                   (scale, "Scale factor"),
                   (count, "How many copies"),
                   (color, "Colour name, default black"),
                   (weights, "One weight per copy"),
                   (origin, "Where to start"),
                   (path, "Points to visit"),
                   (level, "Detail level", schema::integer().minimum(1).maximum(5)))

// Described with Boost.Describe only: no descriptions.
struct PlainArgs {
    long long id = 0;
    std::optional<bool> verbose;
};
BOOST_DESCRIBE_STRUCT(PlainArgs, (), (id, verbose))

struct MulArgs {
    double a = 0;
    double b = 0;
};
ASIO_FULL_MCP_ARGS(MulArgs, (a, "First operand"), (b, "Second operand"))

struct CountArgs {
    int steps = 0;
};
ASIO_FULL_MCP_ARGS(CountArgs, (steps, "How many steps", schema::integer().minimum(1)))

std::string parse_error(const json& args) {
    try {
        (void)asio_full_mcp::parse_args<DrawArgs>(args);
    } catch (const asio_full_mcp::ArgumentError& e) {
        return e.what();
    }
    return "";
}

json valid_draw_args() {
    return {{"label", "hi"}, {"filled", true}, {"scale", 2.5}, {"count", 3}, {"weights", {1, 2.5}},
            {"origin", {{"x", 1}, {"y", -2}}}, {"level", 2}};
}

json call_tool(const McpServerState& state, const std::string& name, const json& arguments) {
    json req = {{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"},
                {"params", {{"name", name}, {"arguments", arguments}}}};
    return asio_full_mcp::testing::dispatch(state, req);
}

std::string result_text(json response) {
    return response["result"]["content"][0]["text"].get<std::string>();
}

} // namespace

TEST_CASE("schema builder: scalar types and modifiers") {
    REQUIRE_EQ(json(schema::number()).dump(), std::string(R"({"type":"number"})"));
    REQUIRE_EQ(json(schema::integer().minimum(1).maximum(20)).dump(),
               std::string(R"({"maximum":20,"minimum":1,"type":"integer"})"));
    REQUIRE_EQ(json(schema::string().description("Unit").enum_({"C", "F"}).default_("C")).dump(),
               std::string(R"({"default":"C","description":"Unit","enum":["C","F"],"type":"string"})"));
    REQUIRE_EQ(json(schema::boolean().description("On?")).dump(),
               std::string(R"({"description":"On?","type":"boolean"})"));
    REQUIRE_EQ(json(schema::array(schema::number())).dump(),
               std::string(R"({"items":{"type":"number"},"type":"array"})"));
    // Modifiers return a copy: the original is unchanged.
    const schema::Schema base = schema::number();
    const schema::Schema described = base.description("x");
    REQUIRE_EQ(base.to_json().dump(), std::string(R"({"type":"number"})"));
    REQUIRE(described.to_json().contains("description"));
}

TEST_CASE("schema builder: object with required and optional fields") {
    const json s = schema::object({
        schema::field("a", schema::number().description("First operand")),
        schema::field("unit", schema::string().enum_({"C", "F"})).optional(),
        schema::field("b", schema::number()),
    });
    REQUIRE_EQ(s.dump(), std::string(R"({"properties":{"a":{"description":"First operand","type":"number"},)"
                                     R"("b":{"type":"number"},"unit":{"enum":["C","F"],"type":"string"}},)"
                                     R"("required":["a","b"],"type":"object"})"));
    // No required fields: no "required" key; no fields: empty properties.
    REQUIRE_EQ(json(schema::object({schema::field("x", schema::boolean()).optional()})).dump(),
               std::string(R"({"properties":{"x":{"type":"boolean"}},"type":"object"})"));
    REQUIRE_EQ(json(schema::object()).dump(), std::string(R"({"properties":{},"type":"object"})"));
    // Nested object and array of objects.
    const json nested = schema::object({schema::field("p", schema::array(schema::object({schema::field("x", schema::integer())})))});
    REQUIRE_EQ(nested.dump(), std::string(R"({"properties":{"p":{"items":{"properties":{"x":{"type":"integer"}},)"
                                          R"("required":["x"],"type":"object"},"type":"array"}},"required":["p"],"type":"object"})"));
}

TEST_CASE("schema_of: struct described with ASIO_FULL_MCP_ARGS") {
    json s = asio_full_mcp::schema_of<DrawArgs>();
    REQUIRE_EQ(s["type"].get<std::string>(), std::string("object"));
    REQUIRE_EQ(s["required"].dump(),
               std::string(R"(["label","filled","scale","count","weights","origin","level"])"));  // optional ones left out
    json p = s["properties"];
    REQUIRE_EQ(p["label"].dump(), std::string(R"({"description":"Text to draw","type":"string"})"));
    REQUIRE_EQ(p["filled"].dump(), std::string(R"({"description":"Fill the shape","type":"boolean"})"));
    REQUIRE_EQ(p["scale"].dump(), std::string(R"({"description":"Scale factor","type":"number"})"));
    REQUIRE_EQ(p["count"].dump(), std::string(R"({"description":"How many copies","minimum":0,"type":"integer"})"));
    REQUIRE_EQ(p["color"].dump(), std::string(R"({"description":"Colour name, default black","type":"string"})"));
    REQUIRE_EQ(p["weights"].dump(), std::string(R"({"description":"One weight per copy","items":{"type":"number"},"type":"array"})"));
    REQUIRE_EQ(p["origin"].dump(), std::string(R"({"description":"Where to start","properties":{"x":{"description":"X coordinate",)"
                                               R"("type":"integer"},"y":{"type":"integer"}},"required":["x","y"],"type":"object"})"));
    REQUIRE_EQ(p["path"]["items"]["type"].get<std::string>(), std::string("object"));
    REQUIRE_EQ(p["level"].dump(), std::string(R"({"description":"Detail level","maximum":5,"minimum":1,"type":"integer"})"));
}

TEST_CASE("schema_of: struct described with BOOST_DESCRIBE_STRUCT") {
    REQUIRE_EQ(asio_full_mcp::schema_of<PlainArgs>().dump(),
               std::string(R"({"properties":{"id":{"type":"integer"},"verbose":{"type":"boolean"}},"required":["id"],"type":"object"})"));
    auto parsed = asio_full_mcp::parse_args<PlainArgs>({{"id", 42}});
    REQUIRE_EQ(parsed.id, 42LL);
    REQUIRE_FALSE(parsed.verbose.has_value());
}

TEST_CASE("schema_of equals the same schema written by hand") {
    const json by_hand = {
        {"type", "object"},
        {"properties", {
            {"a", {{"type", "number"}, {"description", "First operand"}}},
            {"b", {{"type", "number"}, {"description", "Second operand"}}}
        }},
        {"required", json::array({"a", "b"})}
    };
    REQUIRE_EQ(asio_full_mcp::schema_of<MulArgs>().dump(), by_hand.dump());
    const json built = schema::object({schema::field("a", schema::number().description("First operand")),
                                       schema::field("b", schema::number().description("Second operand"))});
    REQUIRE_EQ(built.dump(), by_hand.dump());
}

TEST_CASE("parse_args: valid arguments fill the struct") {
    json args = valid_draw_args();
    args["path"] = {{{"x", 0}, {"y", 0}}, {{"x", 3}, {"y", 4.0}}};  // integral float is an integer
    args["color"] = "red";
    args["unknown"] = 5;  // arguments that are not members are ignored
    auto a = asio_full_mcp::parse_args<DrawArgs>(args);
    REQUIRE_EQ(a.label, std::string("hi"));
    REQUIRE(a.filled);
    REQUIRE_EQ(a.scale, 2.5);
    REQUIRE_EQ(a.count, 3u);
    REQUIRE_EQ(a.weights.size(), std::size_t(2));
    REQUIRE_EQ(a.weights[1], 2.5);
    REQUIRE_EQ(a.origin.y, -2);
    REQUIRE_EQ(*a.color, std::string("red"));
    REQUIRE(a.path.has_value());
    REQUIRE_EQ(a.path->at(1).y, 4);
    REQUIRE_EQ(a.level, 2);
}

TEST_CASE("parse_args: optional members absent or null stay empty") {
    json args = valid_draw_args();
    REQUIRE_FALSE(asio_full_mcp::parse_args<DrawArgs>(args).color.has_value());
    args["color"] = nullptr;
    args["path"] = nullptr;
    auto a = asio_full_mcp::parse_args<DrawArgs>(args);
    REQUIRE_FALSE(a.color.has_value());
    REQUIRE_FALSE(a.path.has_value());
}

TEST_CASE("parse_args: errors name the field") {
    auto with = [](const char* key, json value) {
        json args = valid_draw_args();
        args[key] = std::move(value);
        return parse_error(args);
    };
    json missing = valid_draw_args();
    missing.erase("label");
    REQUIRE_EQ(parse_error(missing), std::string("'label' is required."));
    REQUIRE_EQ(with("label", nullptr), std::string("'label' is required."));
    REQUIRE_EQ(with("label", 5), std::string("'label' must be a string."));
    REQUIRE_EQ(with("filled", "yes"), std::string("'filled' must be true or false."));
    REQUIRE_EQ(with("scale", "2"), std::string("'scale' must be a number."));
    REQUIRE_EQ(with("count", 1.5), std::string("'count' must be an integer."));
    REQUIRE_EQ(with("count", -1), std::string("'count' is out of range."));
    REQUIRE_EQ(with("level", 1e30), std::string("'level' is out of range."));
    REQUIRE_EQ(with("level", 4294967296LL), std::string("'level' is out of range."));
    REQUIRE_EQ(with("weights", 1), std::string("'weights' must be an array."));
    REQUIRE_EQ(with("weights", {1, "x"}), std::string("'weights[1]' must be a number."));
    REQUIRE_EQ(with("origin", 1), std::string("'origin' must be an object."));
    REQUIRE_EQ(with("origin", {{"x", 1}}), std::string("'origin.y' is required."));
    REQUIRE_EQ(with("path", {{{"x", 1}, {"y", true}}}), std::string("'path[0].y' must be an integer."));
    REQUIRE_EQ(with("color", 3), std::string("'color' must be a string."));
}

TEST_CASE("typed_handler: tools/call parses the arguments before the handler runs") {
    McpServerState state;
    int calls = 0;
    std::vector<double> seen;
    state.tools.register_tool({
        .name = "draw",
        .description = "Draws",
        .input_schema = asio_full_mcp::schema_of<DrawArgs>(),
        .handler = asio_full_mcp::typed_handler<DrawArgs>(
            [&](const DrawArgs& args, const ToolContext&) -> net::awaitable<json> {
                ++calls;
                seen = args.weights;
                co_return ToolRegistry::make_text_result(args.label + " x" + std::to_string(args.count));
            })
    });

    // Valid arguments: the handler gets the struct.
    json ok = call_tool(state, "draw", valid_draw_args());
    REQUIRE_EQ(result_text(ok), std::string("hi x3"));
    REQUIRE_FALSE(ok["result"].contains("isError"));
    REQUIRE_EQ(calls, 1);
    REQUIRE_EQ(seen.size(), std::size_t(2));

    // An array element of the wrong type passes the schema check (it does not
    // look into arrays) and is caught by the parser: isError, handler not run.
    json bad_items = valid_draw_args();
    bad_items["weights"] = {1, "x"};
    json r = call_tool(state, "draw", bad_items);
    REQUIRE(r["result"]["isError"].get<bool>());
    REQUIRE_EQ(result_text(r), std::string("Invalid arguments: 'weights[1]' must be a number."));
    REQUIRE_EQ(calls, 1);

    // Missing required and wrong type: rejected by the schema check first,
    // with the same kind of answer.
    json missing = valid_draw_args();
    missing.erase("label");
    r = call_tool(state, "draw", missing);
    REQUIRE(r["result"]["isError"].get<bool>());
    REQUIRE_EQ(result_text(r), std::string("Invalid arguments: 'label' is required."));
    json wrong = valid_draw_args();
    wrong["scale"] = "big";
    r = call_tool(state, "draw", wrong);
    REQUIRE_EQ(result_text(r), std::string("Invalid arguments: 'scale' must be a number."));
    REQUIRE_EQ(calls, 1);

    // Extra arguments are ignored; absent optional members are empty.
    json extra = valid_draw_args();
    extra["something_else"] = {1, 2};
    REQUIRE_EQ(result_text(call_tool(state, "draw", extra)), std::string("hi x3"));
    REQUIRE_EQ(calls, 2);
}

TEST_CASE("typed_handler: a schema that does not match the struct still never reaches the handler") {
    McpServerState state;
    bool called = false;
    state.tools.register_tool({
        .name = "mul",
        .description = "Multiplies",
        .input_schema = schema::object(),  // checks nothing
        .handler = asio_full_mcp::typed_handler<MulArgs>([&](const MulArgs& m) -> net::awaitable<json> {
            called = true;
            co_return ToolRegistry::make_text_result(std::to_string(m.a * m.b));
        })
    });
    json r = call_tool(state, "mul", {{"a", 2}});
    REQUIRE(r["result"]["isError"].get<bool>());
    REQUIRE_EQ(result_text(r), std::string("Invalid arguments: 'b' is required."));
    REQUIRE_FALSE(called);
    REQUIRE_EQ(result_text(call_tool(state, "mul", {{"a", 2}, {"b", 3}})), std::string("6.000000"));
    REQUIRE(called);
}

TEST_CASE("typed_handler: streaming handler reports progress with typed arguments") {
    McpServerState state;
    state.tools.register_tool({
        .name = "count",
        .description = "Counts",
        .input_schema = asio_full_mcp::schema_of<CountArgs>(),
        .streams_progress = true,
        .handler = asio_full_mcp::typed_handler<CountArgs>(
            [](const CountArgs& args, const ToolContext& ctx) -> net::awaitable<json> {
                for (int i = 1; i <= args.steps; ++i) co_await ctx.report_progress(i, args.steps, "step");
                co_return ToolRegistry::make_text_result("done");
            })
    });
    std::vector<double> progress;
    asio_full_mcp::testing::DispatchOptions options;
    options.progress = [&](double p, double, std::string) -> net::awaitable<void> {
        progress.push_back(p);
        co_return;
    };
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                {"params", {{"name", "count"}, {"arguments", {{"steps", 3}}},
                            {"_meta", {{"progressToken", "t"}}}}}};
    json r = asio_full_mcp::testing::dispatch(state, req, std::move(options));
    REQUIRE_EQ(result_text(r), std::string("done"));
    REQUIRE_EQ(progress.size(), std::size_t(3));
}

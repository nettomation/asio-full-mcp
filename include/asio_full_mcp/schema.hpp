// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

// ============================================================================
// JSON Schema builder for tool inputSchemas
//
// A shorter way to write the schemas that tools, elicitation forms and
// typed arguments (typed_args.hpp) use. The result is plain JSON, so it goes
// anywhere a hand-written schema goes:
//
//   namespace schema = asio_full_mcp::schema;
//   .input_schema = schema::object({
//       schema::field("a", schema::number().description("First operand")),
//       schema::field("unit", schema::string().enum_({"C", "F"})).optional(),
//   }),
//
// gives {"type":"object","properties":{"a":{...},"unit":{...}},"required":["a"]}:
// every field is required unless marked optional(). Builders: number(),
// integer(), string(), boolean(), array(items), object(fields). Modifiers
// (each returns a modified copy): description(), enum_(), minimum(),
// maximum(), default_(). The dispatcher checks arguments against type,
// required, properties, minimum, maximum and enum (schema_validation in the
// core); default_ is a hint for clients only. Extra arguments that are not in
// `properties` are accepted.
// ============================================================================

namespace asio_full_mcp::schema {

class Schema {
public:
    Schema() : json_(json::object()) {}
    explicit Schema(json value) : json_(std::move(value)) {}

    Schema description(std::string text) const { return with("description", std::move(text)); }
    Schema enum_(std::vector<json> values) const { return with("enum", json(std::move(values))); }
    Schema minimum(json value) const { return with("minimum", std::move(value)); }
    Schema maximum(json value) const { return with("maximum", std::move(value)); }
    Schema default_(json value) const { return with("default", std::move(value)); }

    const json& to_json() const noexcept { return json_; }

    friend void to_json(json& out, const Schema& s) { out = s.json_; }

private:
    Schema with(const char* key, json value) const {
        Schema copy = *this;
        copy.json_[key] = std::move(value);
        return copy;
    }

    json json_;
};

inline Schema number() { return Schema(json{{"type", "number"}}); }
inline Schema integer() { return Schema(json{{"type", "integer"}}); }
inline Schema string() { return Schema(json{{"type", "string"}}); }
inline Schema boolean() { return Schema(json{{"type", "boolean"}}); }
inline Schema array(const Schema& items) { return Schema(json{{"type", "array"}, {"items", items.to_json()}}); }

// One property of an object schema; required unless optional() is called.
class Field {
public:
    Field(std::string name, Schema schema) : name_(std::move(name)), schema_(std::move(schema)) {}

    Field optional() const {
        Field copy = *this;
        copy.required_ = false;
        return copy;
    }

    const std::string& name() const noexcept { return name_; }
    const Schema& schema() const noexcept { return schema_; }
    bool required() const noexcept { return required_; }

private:
    std::string name_;
    Schema schema_;
    bool required_ = true;
};

inline Field field(std::string name, Schema schema) { return Field(std::move(name), std::move(schema)); }

// {"type":"object","properties":{...}} plus "required" (the non-optional
// fields in the given order) when there is at least one.
inline Schema object(std::vector<Field> fields = {}) {
    json properties = json::object();
    json required = json::array();
    for (auto& f : fields) {
        properties[f.name()] = f.schema().to_json();
        if (f.required()) required.push_back(f.name());
    }
    json out = {{"type", "object"}, {"properties", std::move(properties)}};
    if (!required.empty()) out["required"] = std::move(required);
    return Schema(std::move(out));
}

} // namespace asio_full_mcp::schema

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"

// ============================================================================
// Tool argument validation against the tool's JSON Schema (inputSchema)
//
// The dispatcher runs this before every tool handler, so handlers can read
// their declared arguments without defensive checks, and a missing or
// mistyped argument can never silently turn into a default value.
//
// Supported keywords (the subset MCP tool schemas use in practice):
//   type (string, number, integer, boolean, object, array, null),
//   required, properties, minimum, maximum, enum.
// Other keywords are ignored, i.e. accepted. Nested objects are checked
// recursively.
// ============================================================================

namespace schema_detail {

inline bool matches_type(const json& value, const std::string& type) {
    if (type == "string") return value.is_string();
    if (type == "number") return value.is_number();
    if (type == "integer") {
        if (value.is_number_integer()) return true;
        if (!value.is_number_float()) return false;
        double d = value.get<double>();
        return std::isfinite(d) && d == std::floor(d);
    }
    if (type == "boolean") return value.is_boolean();
    if (type == "object") return value.is_object();
    if (type == "array") return value.is_array();
    if (type == "null") return value.is_null();
    return true;  // unknown type keyword: don't reject
}

inline std::string describe_type(const std::string& type) {
    if (type == "boolean") return "true or false";
    if (type == "integer") return "an integer";
    if (type == "object" || type == "array") return "an " + type;
    return "a " + type;
}

inline std::string format_number(double d) {
    if (d == std::floor(d) && std::abs(d) < 1e15) return std::to_string(static_cast<long long>(d));
    std::ostringstream os;
    os << d;
    return os.str();
}

inline std::string validate_value(const json& value, const json& schema, const std::string& path) {
    if (!schema.is_object()) return "";

    if (auto t = schema.find("type"); t != schema.end()) {
        if (t->is_string() && !matches_type(value, *t)) {
            return "'" + path + "' must be " + describe_type(*t) + ".";
        }
        if (t->is_array()) {  // e.g. ["number", "null"]
            bool any = false;
            for (const auto& alt : *t) any = any || (alt.is_string() && matches_type(value, alt));
            if (!any) return "'" + path + "' has the wrong type.";
        }
    }
    if (auto e = schema.find("enum"); e != schema.end() && e->is_array()) {
        if (std::find(e->begin(), e->end(), value) == e->end()) {
            return "'" + path + "' must be one of " + e->dump() + ".";
        }
    }
    if (value.is_number()) {
        const double v = value.get<double>();
        auto lo = schema.find("minimum");
        auto hi = schema.find("maximum");
        const bool has_lo = lo != schema.end() && lo->is_number();
        const bool has_hi = hi != schema.end() && hi->is_number();
        if ((has_lo && v < lo->get<double>()) || (has_hi && v > hi->get<double>())) {
            if (has_lo && has_hi) {
                return "'" + path + "' must be between " + format_number(lo->get<double>()) + " and " +
                       format_number(hi->get<double>()) + ".";
            }
            return "'" + path + "' must be " + (has_lo ? "at least " + format_number(lo->get<double>())
                                                       : "at most " + format_number(hi->get<double>())) + ".";
        }
    }
    if (value.is_object()) {
        const std::string prefix = path.empty() ? "" : path + ".";
        if (auto req = schema.find("required"); req != schema.end() && req->is_array()) {
            for (const auto& name : *req) {
                if (!name.is_string()) continue;
                auto it = value.find(name.get<std::string>());
                if (it == value.end() || it->is_null()) {
                    return "'" + prefix + name.get<std::string>() + "' is required.";
                }
            }
        }
        if (auto props = schema.find("properties"); props != schema.end() && props->is_object()) {
            for (const auto& [name, sub] : props->items()) {
                auto it = value.find(name);
                if (it == value.end()) continue;
                if (auto err = validate_value(*it, sub, prefix + name); !err.empty()) return err;
            }
        }
    }
    return "";
}

} // namespace schema_detail

// Empty string if `args` satisfies `schema`, otherwise a short message for
// the model, e.g. "'target' is required." or "'state' must be true or false."
inline std::string validate_tool_arguments(const json& args, const json& schema) {
    return schema_detail::validate_value(args, schema, "");
}

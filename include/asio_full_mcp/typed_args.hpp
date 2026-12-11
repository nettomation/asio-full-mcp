// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "schema.hpp"
#include "tool_registry.hpp"

#include <boost/describe/members.hpp>
#include <boost/mp11/algorithm.hpp>
#include <boost/preprocessor/punctuation/comma_if.hpp>
#include <boost/preprocessor/seq/for_each_i.hpp>
#include <boost/preprocessor/stringize.hpp>
#include <boost/preprocessor/tuple/elem.hpp>
#include <boost/preprocessor/tuple/enum.hpp>
#include <boost/preprocessor/tuple/pop_front.hpp>
#include <boost/preprocessor/variadic/to_seq.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

// ============================================================================
// Typed tool arguments
//
// A tool can take its arguments as a C++ struct instead of raw JSON. Describe
// the struct once, next to it (same namespace, namespace scope):
//
//   struct MultiplyArgs {
//       double a = 0;
//       double b = 0;
//   };
//   ASIO_FULL_MCP_ARGS(MultiplyArgs, (a, "First operand"), (b, "Second operand"))
//
// and use it in an ordinary register_tool({...}) block:
//
//   .input_schema = asio_full_mcp::schema_of<MultiplyArgs>(),
//   .handler = asio_full_mcp::typed_handler<MultiplyArgs>(
//       [](const MultiplyArgs& args, const ToolContext& ctx) -> net::awaitable<json> { ... }),
//
// Each entry is (member, "description") or (member, "description", extra)
// where `extra` is a schema::Schema whose keys are added to the member's
// generated schema, e.g. (steps, "Steps", asio_full_mcp::schema::integer().minimum(1)).
// An empty description is left out. A struct described with
// BOOST_DESCRIBE_STRUCT (public members, no descriptions) works too.
//
// Member types: bool (boolean), integral types (integer; unsigned ones get
// "minimum": 0), floating point (number), std::string (string),
// std::optional<T> (T, not required; every other member is required),
// std::vector<T> (array of T) and nested described structs (object).
// The struct must be default-constructible; members that are absent from
// the arguments (only optional ones can be) keep their default value.
//
// typed_handler parses the arguments into the struct before the handler
// runs. The dispatcher has already checked them against the tool's
// inputSchema; what the schema check does not cover (array elements,
// integer ranges of the C++ type, a hand-written schema that does not match
// the struct) is caught here and answered the same way, as a tool result
// with isError = true and "Invalid arguments: '<field>' must be ...", without
// calling the handler. Arguments that are not members are ignored.
// ============================================================================

namespace asio_full_mcp {

// Thrown by parse_args() for arguments that don't fit the struct; what() is
// a message for the model naming the field, e.g. "'items[2]' must be a number."
class ArgumentError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

namespace detail {

// One member described by ASIO_FULL_MCP_ARGS.
template <class S, class M>
struct ArgField {
    M S::*member;
    const char* name;
    const char* description;
    json extra;
};

template <class S, class M>
ArgField<S, M> make_arg_field(M S::*member, const char* name, const char* description) {
    return {member, name, description, json::object()};
}

template <class S, class M>
ArgField<S, M> make_arg_field(M S::*member, const char* name, const char* description, const schema::Schema& extra) {
    return {member, name, description, extra.to_json()};
}

// Never viable; makes the name known so the call below finds the overload
// ASIO_FULL_MCP_ARGS defines next to the struct (argument-dependent lookup).
void asio_full_mcp_arg_fields() = delete;

template <class T>
concept has_arg_fields = requires(const T* p) { asio_full_mcp_arg_fields(p); };

template <class T>
concept described_args = has_arg_fields<T> || boost::describe::has_describe_members<T>::value;

template <class T> struct is_optional : std::false_type {};
template <class T> struct is_optional<std::optional<T>> : std::true_type {};
template <class T> struct is_vector : std::false_type {};
template <class T, class A> struct is_vector<std::vector<T, A>> : std::true_type {};

template <class>
inline constexpr bool unsupported_type = false;

// Calls f(name, member pointer, description, extra schema) for each member.
template <class T, class F>
void for_each_arg_field(F&& f) {
    if constexpr (has_arg_fields<T>) {
        std::apply([&](const auto&... field) { (f(field.name, field.member, field.description, field.extra), ...); },
                   asio_full_mcp_arg_fields(static_cast<const T*>(nullptr)));
    } else {
        using members = boost::describe::describe_members<T, boost::describe::mod_public>;
        boost::mp11::mp_for_each<members>([&](auto d) { f(d.name, d.pointer, "", json::object()); });
    }
}

template <class T> json schema_for();

template <class T>
json object_schema_for() {
    json properties = json::object();
    json required = json::array();
    for_each_arg_field<T>([&](const char* name, auto member, const char* description, const json& extra) {
        using M = std::remove_cvref_t<decltype(std::declval<T&>().*member)>;
        json prop = schema_for<M>();
        if (description && *description) prop["description"] = description;
        prop.update(extra);
        properties[name] = std::move(prop);
        if (!is_optional<M>::value) required.push_back(name);
    });
    json out = {{"type", "object"}, {"properties", std::move(properties)}};
    if (!required.empty()) out["required"] = std::move(required);
    return out;
}

template <class T>
json schema_for() {
    if constexpr (std::is_same_v<T, bool>) {
        return {{"type", "boolean"}};
    } else if constexpr (std::is_integral_v<T>) {
        json out = {{"type", "integer"}};
        if constexpr (std::is_unsigned_v<T>) out["minimum"] = 0;
        return out;
    } else if constexpr (std::is_floating_point_v<T>) {
        return {{"type", "number"}};
    } else if constexpr (std::is_same_v<T, std::string>) {
        return {{"type", "string"}};
    } else if constexpr (is_optional<T>::value) {
        return schema_for<typename T::value_type>();
    } else if constexpr (is_vector<T>::value) {
        return {{"type", "array"}, {"items", schema_for<typename T::value_type>()}};
    } else if constexpr (described_args<T>) {
        return object_schema_for<T>();
    } else {
        static_assert(unsupported_type<T>, "typed tool arguments: unsupported member type (use bool, integers, "
                                           "floating point, std::string, std::optional, std::vector or a struct "
                                           "described with ASIO_FULL_MCP_ARGS)");
        return {};
    }
}

[[noreturn]] inline void argument_error(const std::string& path, const std::string& what) {
    throw ArgumentError("'" + path + "' " + what);
}

template <class T>
void parse_integer(const json& v, const std::string& path, T& out) {
    if (v.is_number_unsigned()) {
        auto u = v.get<std::uint64_t>();
        if (!std::in_range<T>(u)) argument_error(path, "is out of range.");
        out = static_cast<T>(u);
    } else if (v.is_number_integer()) {
        auto s = v.get<std::int64_t>();
        if (!std::in_range<T>(s)) argument_error(path, "is out of range.");
        out = static_cast<T>(s);
    } else if (v.is_number_float()) {
        const double d = v.get<double>();
        if (!std::isfinite(d) || d != std::floor(d)) argument_error(path, "must be an integer.");
        // 2^63 bounds: every double strictly inside converts to int64 exactly.
        if (d <= -9223372036854775808.0 || d >= 9223372036854775808.0) argument_error(path, "is out of range.");
        const auto s = static_cast<std::int64_t>(d);
        if (!std::in_range<T>(s)) argument_error(path, "is out of range.");
        out = static_cast<T>(s);
    } else {
        argument_error(path, "must be an integer.");
    }
}

template <class T>
void parse_value(const json& v, const std::string& path, T& out);

template <class T>
void parse_object(const json& v, const std::string& path, T& out) {
    if (!v.is_object()) argument_error(path, "must be an object.");
    const std::string prefix = path.empty() ? "" : path + ".";
    for_each_arg_field<T>([&](const char* name, auto member, const char*, const json&) {
        using M = std::remove_cvref_t<decltype(out.*member)>;
        auto it = v.find(name);
        if (it != v.end() && !it->is_null()) {
            parse_value(*it, prefix + name, out.*member);
        } else if constexpr (is_optional<M>::value) {
            out.*member = std::nullopt;
        } else {
            argument_error(prefix + name, "is required.");
        }
    });
}

template <class T>
void parse_value(const json& v, const std::string& path, T& out) {
    if constexpr (std::is_same_v<T, bool>) {
        if (!v.is_boolean()) argument_error(path, "must be true or false.");
        out = v.get<bool>();
    } else if constexpr (std::is_integral_v<T>) {
        parse_integer(v, path, out);
    } else if constexpr (std::is_floating_point_v<T>) {
        if (!v.is_number()) argument_error(path, "must be a number.");
        out = v.get<T>();
    } else if constexpr (std::is_same_v<T, std::string>) {
        if (!v.is_string()) argument_error(path, "must be a string.");
        out = v.get<std::string>();
    } else if constexpr (is_optional<T>::value) {
        if (v.is_null()) {
            out = std::nullopt;
        } else {
            typename T::value_type inner{};
            parse_value(v, path, inner);
            out = std::move(inner);
        }
    } else if constexpr (is_vector<T>::value) {
        if (!v.is_array()) argument_error(path, "must be an array.");
        T items;
        items.reserve(v.size());
        for (std::size_t i = 0; i < v.size(); ++i) {
            typename T::value_type item{};
            parse_value(v[i], path + "[" + std::to_string(i) + "]", item);
            items.push_back(std::move(item));
        }
        out = std::move(items);
    } else if constexpr (described_args<T>) {
        parse_object(v, path, out);
    } else {
        static_assert(unsupported_type<T>, "typed tool arguments: unsupported member type");
    }
}

template <class Args, class F>
net::awaitable<json> call_typed_handler(std::shared_ptr<F> handler, Args args, const ToolContext& ctx) {
    if constexpr (std::is_invocable_v<F&, const Args&, const ToolContext&>) {
        co_return co_await (*handler)(std::as_const(args), ctx);
    } else {
        co_return co_await (*handler)(std::as_const(args));
    }
}

inline net::awaitable<json> invalid_arguments_result(std::string message) {
    co_return ToolRegistry::make_text_result("Invalid arguments: " + message, true);
}

} // namespace detail

// The inputSchema of a described struct: {"type":"object","properties":
// {...},"required":[...]}, members in declaration order.
template <class Args>
    requires detail::described_args<Args>
json schema_of() {
    return detail::object_schema_for<Args>();
}

// Parses tool arguments (a JSON object) into a described struct; throws
// ArgumentError naming the first field that doesn't fit.
template <class Args>
    requires detail::described_args<Args>
Args parse_args(const json& args) {
    Args out{};
    detail::parse_object(args, "", out);
    return out;
}

// Wraps `handler`, called as handler(const Args&, const ToolContext&) (or
// handler(const Args&)) and returning net::awaitable<json>, into a
// ToolHandler: the arguments are parsed into Args first; if they don't fit,
// the call gets an isError tool result ("Invalid arguments: ...") and the
// handler is not called. Works for streaming tools too (ctx is the same).
template <class Args, class F>
    requires detail::described_args<Args>
ToolHandler typed_handler(F handler) {
    static_assert(std::is_invocable_r_v<net::awaitable<json>, F&, const Args&, const ToolContext&> ||
                      std::is_invocable_r_v<net::awaitable<json>, F&, const Args&>,
                  "typed_handler: the handler must take (const Args&, const ToolContext&) or (const Args&) "
                  "and return net::awaitable<json>");
    auto shared = std::make_shared<F>(std::move(handler));
    return [shared](const json& args, const ToolContext& ctx) -> net::awaitable<json> {
        // Parsed here, before the coroutine starts: `args` is only borrowed.
        std::optional<Args> parsed;
        std::string error;
        try {
            parsed = parse_args<Args>(args);
        } catch (const ArgumentError& e) {
            error = e.what();
        }
        if (!parsed) return detail::invalid_arguments_result(std::move(error));
        return detail::call_typed_handler<Args>(shared, std::move(*parsed), ctx);
    };
}

} // namespace asio_full_mcp

// Describes the members of a tool-arguments struct, at namespace scope in the
// struct's namespace:
//   ASIO_FULL_MCP_ARGS(Struct, (member, "description"), (member, "description", extra_schema), ...)
#define ASIO_FULL_MCP_ARGS(Struct, ...)                                                                     \
    [[maybe_unused]] inline auto asio_full_mcp_arg_fields(const Struct*) {                                \
        return std::make_tuple(BOOST_PP_SEQ_FOR_EACH_I(ASIO_FULL_MCP_DETAIL_ARG_FIELD, Struct,              \
                                                       BOOST_PP_VARIADIC_TO_SEQ(__VA_ARGS__)));             \
    }

#define ASIO_FULL_MCP_DETAIL_ARG_FIELD(r, Struct, i, entry)                                                 \
    BOOST_PP_COMMA_IF(i)::asio_full_mcp::detail::make_arg_field(                                            \
        &Struct::BOOST_PP_TUPLE_ELEM(0, entry), BOOST_PP_STRINGIZE(BOOST_PP_TUPLE_ELEM(0, entry)),          \
        BOOST_PP_TUPLE_ENUM(BOOST_PP_TUPLE_POP_FRONT(entry)))

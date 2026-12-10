// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

struct McpServerState;

// ============================================================================
// Plugin Aggregator
//
// Allows tool/resource/prompt registrations to live in their own
// self-contained source files instead of being hardcoded inline in
// server_state.cpp. Each plugin file defines a free function that takes
// the McpServerState and registers whatever it needs, then registers that
// function with this aggregator via the REGISTER_MCP_PLUGIN macro at
// static-initialization time. build_default_server() calls apply_enabled(),
// which runs every registered plugin in registration order, except those
// named in MCP_DISABLED_PLUGINS.
//
// Adding a feature therefore never requires touching server_state.cpp: add
// a .cpp file (the application's own folder, or
// examples/example_server/plugins/ for demos) to an OBJECT plugin library in CMakeLists.txt and use REGISTER_MCP_PLUGIN.
// The name given to REGISTER_MCP_PLUGIN is what MCP_DISABLED_PLUGINS matches.
//
// A static initializer only runs if its object file is linked: a linker
// drops plugin objects from a static archive (.a/.lib) because nothing
// references them. Build plugins with the CMake helper
// asio_full_mcp_add_plugin() (an OBJECT library) and the server with
// asio_full_mcp_add_server(), or register explicitly with
// asio_full_mcp::add_plugin() before run_server() (works from any library).
//
// Plugin names are unique: the first registration of a name wins and later
// ones with the same name are ignored (register_plugin()/add_plugin() return
// false), whether they come from REGISTER_MCP_PLUGIN or add_plugin(). So a
// plugin may provide both, and an explicit add_plugin() call for a plugin
// whose static initializer already ran is a harmless no-op.
// ============================================================================

class PluginRegistry {
public:
    using PluginFn = std::function<void(McpServerState&)>;

    static PluginRegistry& instance() {
        static PluginRegistry registry;
        return registry;
    }

    // Registers a plugin function to be invoked by apply_all(), from
    // static-initialization time (REGISTER_MCP_PLUGIN) or explicitly
    // (asio_full_mcp::add_plugin()). Returns false and ignores the call if a
    // plugin with this name is already registered (the first one wins).
    // Not thread-safe: register before the server is built.
    bool register_plugin(std::string name, PluginFn fn) {
        for (const auto& entry : plugins_) {
            if (entry.first == name) return false;
        }
        plugins_.emplace_back(std::move(name), std::move(fn));
        return true;
    }

    // Invokes every registered plugin function against the given state, in
    // the order they were registered.
    void apply_all(McpServerState& state) const {
        for (const auto& [name, fn] : plugins_) {
            if (fn) fn(state);
        }
    }

    // Like apply_all(), but skips plugins whose registered name is listed in
    // `disabled` (exact match, e.g. "multiply"). Names that match no plugin
    // are ignored. Returns the names skipped.
    std::vector<std::string> apply_enabled(McpServerState& state,
                                           const std::vector<std::string>& disabled) const {
        std::vector<std::string> skipped;
        for (const auto& [name, fn] : plugins_) {
            if (std::find(disabled.begin(), disabled.end(), name) != disabled.end()) {
                skipped.push_back(name);
                continue;
            }
            if (fn) fn(state);
        }
        return skipped;
    }

    // Parses a comma-separated list such as MCP_DISABLED_PLUGINS
    // ("multiply, slow_countdown"); whitespace and empty items ignored.
    static std::vector<std::string> parse_list(const char* csv) {
        std::vector<std::string> out;
        if (!csv) return out;
        std::string item;
        for (const char* p = csv;; ++p) {
            if (*p == ',' || *p == '\0') {
                auto b = item.find_first_not_of(" \t");
                auto e = item.find_last_not_of(" \t");
                if (b != std::string::npos) out.push_back(item.substr(b, e - b + 1));
                item.clear();
                if (*p == '\0') break;
            } else {
                item += *p;
            }
        }
        return out;
    }

    std::size_t plugin_count() const noexcept {
        return plugins_.size();
    }

private:
    std::vector<std::pair<std::string, PluginFn>> plugins_;
};

// Helper type whose constructor performs the registration, so a plugin
// file can simply declare a static instance of it at namespace scope to
// hook itself in before main() runs.
struct McpPluginRegistrar {
    McpPluginRegistrar(const char* name, PluginRegistry::PluginFn fn) {
        PluginRegistry::instance().register_plugin(name, std::move(fn));
    }
};

// Registers `fn` (a callable taking McpServerState&) as a plugin named
// `name` (a string literal, e.g. "multiply"; the name MCP_DISABLED_PLUGINS
// matches), via a uniquely-named static registrar object. Place this at
// namespace scope in a plugin .cpp file:
//   REGISTER_MCP_PLUGIN("multiply", register_multiply_tool);
#define MCP_PLUGIN_CONCAT_INNER(a, b) a##b
#define MCP_PLUGIN_CONCAT(a, b) MCP_PLUGIN_CONCAT_INNER(a, b)

#define REGISTER_MCP_PLUGIN(name, fn) \
    static McpPluginRegistrar MCP_PLUGIN_CONCAT(mcp_plugin_registrar_, __LINE__)(name, fn)

namespace asio_full_mcp {

// Explicit registration, the fallback for plugins that can't rely on a
// static initializer (e.g. compiled into a static library): call it from
// main() before run_server():
//
//   int main(int argc, char* argv[]) {
//       asio_full_mcp::add_plugin("multiply", register_multiply_tool);
//       return asio_full_mcp::run_server(argc, argv);
//   }
//
// Same registry as REGISTER_MCP_PLUGIN: plugins run in registration order
// (static ones first), MCP_DISABLED_PLUGINS matches `name` exactly, and a
// name that is already registered is ignored (returns false).
inline bool add_plugin(std::string name, PluginRegistry::PluginFn fn) {
    return PluginRegistry::instance().register_plugin(std::move(name), std::move(fn));
}

} // namespace asio_full_mcp

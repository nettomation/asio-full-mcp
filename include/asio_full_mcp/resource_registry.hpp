// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "completion.hpp"

// ============================================================================
// Resource Registry Abstraction
// ============================================================================

struct ResourceContent {
    std::string uri;
    std::string mime_type = "text/plain";
    std::string text;
    std::string blob_base64;

    static ResourceContent from_text(std::string u, std::string mime, std::string body) {
        return {std::move(u), std::move(mime), std::move(body), ""};
    }

    static ResourceContent from_blob(std::string u, std::string mime, std::string b64) {
        return {std::move(u), std::move(mime), "", std::move(b64)};
    }

    json to_json() const {
        json item = {
            {"uri", uri},
            {"mimeType", mime_type}
        };
        if (!blob_base64.empty()) {
            item["blob"] = blob_base64;
        } else {
            item["text"] = text;
        }
        return item;
    }
};

using ResourceVariables = std::unordered_map<std::string, std::string>;
using ResourceReader = std::function<net::awaitable<std::optional<ResourceContent>>(
    const std::string& uri,
    const ResourceVariables& vars
)>;

struct StaticResourceDefinition {
    std::string uri;
    std::string name;
    std::string description;
    std::string mime_type = "text/plain";
    ResourceReader reader;
};

struct ResourceTemplateDefinition {
    std::string uri_template;
    std::string name;
    std::string description;
    std::string mime_type = "text/plain";
    ResourceReader reader;
    // Suggestions per template variable name (completion/complete,
    // completion.hpp), e.g. {{"item_id", complete_from({"a", "b"})}}.
    std::unordered_map<std::string, CompletionHandler> completions = {};
};

class ResourceRegistry {
public:
    using ChangeCallback = std::function<void()>;

    // Installs a callback invoked after the resource set changes. Used to
    // emit notifications/resources/list_changed.
    void set_change_callback(ChangeCallback cb) {
        on_changed_ = std::move(cb);
    }

    void register_resource(StaticResourceDefinition def) {
        std::string uri = def.uri;
        if (static_resources_.find(uri) == static_resources_.end()) {
            static_order_.push_back(uri);
        }
        static_resources_[std::move(uri)] = std::move(def);
        notify_changed();
    }

    // Removes a previously registered static resource by URI. Returns true
    // if a resource was actually removed.
    bool remove_resource(const std::string& uri) {
        if (static_resources_.erase(uri) == 0) {
            return false;
        }
        static_order_.erase(std::remove(static_order_.begin(), static_order_.end(), uri), static_order_.end());
        notify_changed();
        return true;
    }

    void register_template(ResourceTemplateDefinition def) {
        templates_.push_back(std::move(def));
        notify_changed();
    }

    // The template registered with exactly this uriTemplate (completion
    // requests name templates by their uriTemplate), or nullptr.
    const ResourceTemplateDefinition* find_template(const std::string& uri_template) const {
        for (const auto& tmpl : templates_) {
            if (tmpl.uri_template == uri_template) return &tmpl;
        }
        return nullptr;
    }

    // True if any template variable offers completions.
    bool has_completions() const {
        for (const auto& tmpl : templates_) {
            for (const auto& [name, handler] : tmpl.completions) {
                if (handler) return true;
            }
        }
        return false;
    }

    json list_resources_json() const {
        json arr = json::array();
        for (const auto& uri : static_order_) {
            const auto& def = static_resources_.at(uri);
            arr.push_back({
                {"uri", def.uri},
                {"name", def.name},
                {"description", def.description},
                {"mimeType", def.mime_type}
            });
        }
        return arr;
    }

    json list_templates_json() const {
        json arr = json::array();
        for (const auto& tmpl : templates_) {
            arr.push_back({
                {"uriTemplate", tmpl.uri_template},
                {"name", tmpl.name},
                {"description", tmpl.description},
                {"mimeType", tmpl.mime_type}
            });
        }
        return arr;
    }

    net::awaitable<std::optional<ResourceContent>> read(const std::string& uri) const {
        auto it = static_resources_.find(uri);
        if (it != static_resources_.end()) {
            co_return co_await it->second.reader(uri, {});
        }

        for (const auto& tmpl : templates_) {
            ResourceVariables vars;
            if (match_uri_template(tmpl.uri_template, uri, vars)) {
                co_return co_await tmpl.reader(uri, vars);
            }
        }

        co_return std::nullopt;
    }

private:
    static bool match_uri_template(
        const std::string& pattern,
        const std::string& uri,
        ResourceVariables& out_vars
    ) {
        std::size_t p = 0;
        std::size_t u = 0;
        out_vars.clear();

        while (p < pattern.size() && u < uri.size()) {
            if (pattern[p] == '{') {
                std::size_t close = pattern.find('}', p + 1);
                if (close == std::string::npos) return false;

                std::string var_name = pattern.substr(p + 1, close - (p + 1));
                p = close + 1;

                if (p == pattern.size()) {
                    std::string val = uri.substr(u);
                    if (val.empty()) return false;
                    out_vars[std::move(var_name)] = std::move(val);
                    u = uri.size();
                } else {
                    char next_literal = pattern[p];
                    std::size_t next_u = uri.find(next_literal, u);
                    if (next_u == std::string::npos || next_u == u) return false;
                    out_vars[std::move(var_name)] = uri.substr(u, next_u - u);
                    u = next_u;
                }
            } else {
                if (pattern[p] != uri[u]) return false;
                ++p;
                ++u;
            }
        }
        return p == pattern.size() && u == uri.size();
    }

    void notify_changed() const {
        if (on_changed_) on_changed_();
    }

    std::vector<std::string> static_order_;
    std::unordered_map<std::string, StaticResourceDefinition> static_resources_;
    std::vector<ResourceTemplateDefinition> templates_;
    ChangeCallback on_changed_;
};


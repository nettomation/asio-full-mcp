// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "completion.hpp"
#include "resource_registry.hpp"
#include "tool_registry.hpp"  // ToolContext

// ============================================================================
// Prompt Registry Abstraction
// ============================================================================

struct PromptArgument {
    std::string name;
    std::string description;
    bool required = false;
    // Suggestions for this argument (completion/complete, completion.hpp).
    CompletionHandler completion = {};
};

struct PromptMessage {
    std::string role;
    json content;

    static PromptMessage user_text(std::string text) {
        return {"user", {{"type", "text"}, {"text", std::move(text)}}};
    }

    static PromptMessage assistant_text(std::string text) {
        return {"assistant", {{"type", "text"}, {"text", std::move(text)}}};
    }

    static PromptMessage user_resource(ResourceContent resource) {
        return {"user", {{"type", "resource"}, {"resource", resource.to_json()}}};
    }

    json to_json() const {
        return {
            {"role", role},
            {"content", content}
        };
    }
};

struct PromptResult {
    std::string description;
    std::vector<PromptMessage> messages;

    json to_json() const {
        json msg_arr = json::array();
        for (const auto& msg : messages) {
            msg_arr.push_back(msg.to_json());
        }
        json res = {{"messages", std::move(msg_arr)}};
        if (!description.empty()) {
            res["description"] = description;
        }
        return res;
    }
};

using PromptArgumentsMap = std::unordered_map<std::string, std::string>;
// `ctx`: the same per-request context tools get (ToolContext); a prompt can
// ask the client with ctx.elicit()/sample()/list_roots()/ask() under
// 2026-07-28 (InputRequiredResult on prompts/get); under 2025-11-25 these
// answer "unsupported".
using PromptHandler = std::function<net::awaitable<PromptResult>(const PromptArgumentsMap& args, const ToolContext& ctx)>;

struct PromptDefinition {
    std::string name;
    std::string description;
    std::vector<PromptArgument> arguments;
    PromptHandler handler;
};

class PromptRegistry {
public:
    using ChangeCallback = std::function<void()>;

    // Installs a callback invoked after the prompt set changes. Used to
    // emit notifications/prompts/list_changed.
    void set_change_callback(ChangeCallback cb) {
        on_changed_ = std::move(cb);
    }

    void register_prompt(PromptDefinition def) {
        std::string name = def.name;
        if (prompts_.find(name) == prompts_.end()) {
            order_.push_back(name);
        }
        prompts_[std::move(name)] = std::move(def);
        notify_changed();
    }

    // Removes a previously registered prompt by name. Returns true if a
    // prompt was actually removed.
    bool remove_prompt(const std::string& name) {
        if (prompts_.erase(name) == 0) {
            return false;
        }
        order_.erase(std::remove(order_.begin(), order_.end(), name), order_.end());
        notify_changed();
        return true;
    }


    const PromptDefinition* find_prompt(const std::string& name) const {
        auto it = prompts_.find(name);
        return (it != prompts_.end()) ? &it->second : nullptr;
    }

    // True if any argument of any prompt offers completions.
    bool has_completions() const {
        for (const auto& [name, def] : prompts_) {
            for (const auto& arg : def.arguments) {
                if (arg.completion) return true;
            }
        }
        return false;
    }

    json list_prompts_json() const {
        json arr = json::array();
        for (const auto& name : order_) {
            const auto& def = prompts_.at(name);
            json args_arr = json::array();
            for (const auto& arg : def.arguments) {
                args_arr.push_back({
                    {"name", arg.name},
                    {"description", arg.description},
                    {"required", arg.required}
                });
            }
            arr.push_back({
                {"name", def.name},
                {"description", def.description},
                {"arguments", std::move(args_arr)}
            });
        }
        return arr;
    }

private:
    void notify_changed() const {
        if (on_changed_) on_changed_();
    }

    std::vector<std::string> order_;
    std::unordered_map<std::string, PromptDefinition> prompts_;
    ChangeCallback on_changed_;
};


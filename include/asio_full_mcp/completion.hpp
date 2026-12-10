// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "tool_registry.hpp"  // ToolContext

#include <algorithm>
#include <cctype>

// ============================================================================
// Argument completion (completion/complete)
//
// A plugin offers completions for one prompt argument
// (PromptArgument::completion) or one resource template variable
// (ResourceTemplateDefinition::completions, keyed by variable name). The
// handler gets the value typed so far, the arguments the user already filled
// in (`context.arguments` of the request) and the request context (bearer
// token, revision, ...), and returns its suggestions ranked by relevance.
// The library answers {completion: {values, total, hasMore}} and sends at
// most kMaxCompletionValues of them (spec: "Maximum 100 items per response").
// The `completions` capability is advertised only while at least one prompt
// argument or template variable has a handler.
// ============================================================================

using CompletionArguments = std::unordered_map<std::string, std::string>;
using CompletionHandler = std::function<net::awaitable<std::vector<std::string>>(
    const std::string& value, const CompletionArguments& context, const ToolContext& ctx)>;

inline constexpr std::size_t kMaxCompletionValues = 100;

// A handler that offers the fixed `options` starting with the typed value
// (case-insensitive), in the given order.
inline CompletionHandler complete_from(std::vector<std::string> options) {
    return [options = std::move(options)](const std::string& value, const CompletionArguments&,
                                          const ToolContext&) -> net::awaitable<std::vector<std::string>> {
        auto lower = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
            return s;
        };
        const std::string prefix = lower(value);
        std::vector<std::string> out;
        for (const auto& option : options) {
            if (lower(option).compare(0, prefix.size(), prefix) == 0) out.push_back(option);
        }
        co_return out;
    };
}

// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

#include <atomic>

// ============================================================================
// ServerStats: usage numbers for the operator, no personal data
//
// Counts only: tool calls per tool (and how many returned an error); plugins
// add their own sections (e.g. sign-ins, demo accounts).
// Nothing identifying is kept: no IPs, e-mails, tokens, session or device
// ids, no arguments. Everything is in memory and starts at zero with the
// process; the hourly log line (run_server.cpp) is what survives restarts.
//
// Shown on the local-only /stats page (stats_routes.hpp). Thread-safe.
// ============================================================================

class ServerStats {
public:
    using Section = std::function<json()>;

    // const: the dispatcher sees the server state as const; counting is not
    // a change of the server's behaviour.
    void record_tool_call(const std::string& tool, bool is_error) const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto& t = tools_[tool];
        ++t.calls;
        if (is_error) ++t.errors;
    }

    // A plugin's own numbers, computed when the stats are read; shown under
    // `name` (registering a name twice replaces the earlier one).
    void add_section(std::string name, Section section) {
        std::lock_guard<std::mutex> lock(mutex_);
        sections_[std::move(name)] = std::move(section);
    }

    // {"tool_calls": {"total", "errors", "by_tool": {name: {calls, errors}}},
    //  <section name>: <section json>, ...}
    json snapshot() const {
        std::map<std::string, Section> sections;
        json out = json::object();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            std::uint64_t total = 0, errors = 0;
            json by_tool = json::object();
            for (const auto& [name, t] : tools_) {
                total += t.calls;
                errors += t.errors;
                by_tool[name] = {{"calls", t.calls}, {"errors", t.errors}};
            }
            out["tool_calls"] = {{"total", total}, {"errors", errors}, {"by_tool", std::move(by_tool)}};
            sections = sections_;
        }
        // Outside the lock: sections may take their own locks.
        for (const auto& [name, section] : sections) {
            if (section) out[name] = section();
        }
        return out;
    }

private:
    struct ToolCounts {
        std::uint64_t calls = 0;
        std::uint64_t errors = 0;
    };
    mutable std::mutex mutex_;
    mutable std::map<std::string, ToolCounts> tools_;
    std::map<std::string, Section> sections_;
};

// A counter for plugin sections (copyable snapshot via load()).
using StatCounter = std::atomic<std::uint64_t>;

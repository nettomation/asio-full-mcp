// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"

#include <string_view>

// ============================================================================
// Input from the client: what a handler can ask the client during a request
//
// MCP has three requests a server can send the client while it handles a
// request: elicitation/create (ask the user to fill in a form),
// sampling/createMessage (ask the client's LLM for a completion) and
// roots/list (ask for the client's filesystem roots). Handlers ask through
// ToolContext (elicit(), sample(), list_roots(), or several at once with
// ask()); the library picks the mechanism per request (tool_registry.hpp).
//
// InputRequest: one question, with a key the handler chooses (unique within
// the request; "" = the library numbers it, "elicit-1", "sample-2", ...).
// The key is what a 2026-07-28 client answers under (MRTR inputResponses).
// InputResult: the answer.
// ============================================================================

inline constexpr std::string_view kElicitationMethod = "elicitation/create";
inline constexpr std::string_view kSamplingMethod = "sampling/createMessage";
inline constexpr std::string_view kRootsMethod = "roots/list";

struct InputRequest {
    std::string key;     // "" = numbered by the library
    std::string method;  // one of the three methods above
    json params = json::object();
    // 2026-07-28: an answer counts only if it comes with the requestState
    // of the round that asked this question, i.e. the client really showed
    // it (default; right for confirmations before an action). false: an
    // answer the client sends up front, without having been asked, counts
    // too (spec: servers SHOULD use what they recognise; the conformance
    // suite answers fixed keys like "user_name" up front).
    bool require_asked = true;

    // A form question: `requested_schema` is a flat JSON object schema of
    // the fields to fill in (string, number, integer, boolean, enum).
    static InputRequest elicitation(std::string message, json requested_schema, std::string key = "") {
        return {std::move(key), std::string(kElicitationMethod),
                {{"mode", "form"}, {"message", std::move(message)}, {"requestedSchema", std::move(requested_schema)}}};
    }

    // An LLM completion: `params` are CreateMessageRequest params
    // ({"messages": [...], "maxTokens": N, optional "systemPrompt", ...}).
    static InputRequest sampling(json params, std::string key = "") {
        return {std::move(key), std::string(kSamplingMethod), std::move(params)};
    }

    // The client's roots.
    static InputRequest roots(std::string key = "") {
        return {std::move(key), std::string(kRootsMethod), json::object()};
    }
};

// The answer to an InputRequest.
struct InputResult {
    // "accept": the client answered; `content` holds
    //     elicitation/create:     the form fields ({"name": "Ada"})
    //     sampling/createMessage: the CreateMessageResult ({"role", "content", "model", ...})
    //     roots/list:             the ListRootsResult ({"roots": [...]})
    // "decline" / "cancel": the user said no or closed the form (elicitation
    //     only); "cancel" also on timeout, error or an answer that doesn't
    //     match the request (e.g. not the requested schema);
    // "unsupported": the client can't be asked this on this request (it did
    //     not declare the capability, or the revision/transport can't carry
    //     it, see ToolContext::ask());
    // "input_required": a 2026-07-28 request whose answer is not there yet.
    //     The library then sends the question to the client and discards the
    //     handler's result; the request runs again when the client retries
    //     with the answer (input_required.hpp).
    // So: act only on "accept".
    std::string action;
    json content = json::object();

    bool accepted() const { return action == "accept"; }
};

// The result of ToolContext::elicit() (same type as every other answer).
using ElicitResult = InputResult;

// The client declared form elicitation: capabilities.elicitation is {}
// (spec 2025-06-18) or contains "form" (2025-11-25; {"url": {}} alone is URL
// mode only, which this server doesn't use).
inline bool client_supports_form_elicitation(const json& capabilities) {
    if (!capabilities.is_object()) return false;
    auto e = capabilities.find("elicitation");
    if (e == capabilities.end() || !e->is_object()) return false;
    return e->empty() || e->contains("form");
}

// The client declared the capability `method` needs (spec: "Servers MUST NOT
// send an inputRequests that the client has not declared support for"):
// form elicitation, `sampling` or `roots`. False for any other method.
inline bool client_supports_input(std::string_view method, const json& capabilities) {
    if (method == kElicitationMethod) return client_supports_form_elicitation(capabilities);
    const char* name = method == kSamplingMethod ? "sampling" : method == kRootsMethod ? "roots" : nullptr;
    if (!name || !capabilities.is_object()) return false;
    auto c = capabilities.find(name);
    return c != capabilities.end() && c->is_object();
}

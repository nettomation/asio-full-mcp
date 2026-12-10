// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "asio_full_mcp/common.hpp"
#include "asio_full_mcp/client_input.hpp"
#include "schema_validation.hpp"
#include "asio_full_mcp/tool_registry.hpp"
#include "oauth/protocol.hpp"

#include <openssl/hmac.h>

#include <stdexcept>

// ============================================================================
// MCP 2026-07-28 Multi Round-Trip Requests (MRTR) for ToolContext::ask()
//
// Spec: basic/patterns/mrtr, server/tools "Input Required Tool Results".
// 2026-07-28 has no server-to-client requests: instead of sending
// elicitation/create, sampling/createMessage or roots/list, the server
// answers tools/call or prompts/get with an InputRequiredResult
// {resultType: "input_required", inputRequests, requestState}; the client
// gathers the answers and RETRIES the request (new JSON-RPC id) with
// params.inputResponses (answers by key) and the requestState echoed.
//
// Plugins don't see any of this: they call ctx.elicit() / sample() /
// list_roots() / ask() as for a 2025-11-25 session. For a 2026-07-28 request
// the dispatcher installs the callback made by make_mrtr_input_callback():
//   - each InputRequest has a key: the handler's own, or "<kind>-<n>" for
//     the n-th request of the run ("elicit-1", "sample-2", "roots-3");
//   - a method the client did not declare in this request's capabilities
//     gets "unsupported" and is not asked (spec: "Servers MUST NOT send an
//     inputRequests that the client has not declared support for");
//   - answered (in this retry's inputResponses, or in an earlier round,
//     carried in the state): the answer is returned. An answer that doesn't
//     fit the request (elicitation: not the schema, unknown action;
//     sampling: no role/content; roots: no roots array) becomes "cancel",
//     as for elicitation/create;
//   - not answered yet: "input_required" at once. The handler must return
//     without acting (any result but "accept" means: do nothing); the
//     dispatcher discards its result and sends ONE InputRequiredResult with
//     every request still open in this run (several per round: ask() them
//     together, or keep asking independent questions before returning).
// The handler runs again from the start on every retry, so it asks BEFORE
// it changes anything.
//
// Answers in inputResponses count for keys the state says were asked (with
// the same question). An answer the client sends without having been asked
// (no requestState, or a key the state doesn't list) counts only for
// requests with require_asked = false (default true, so a confirmation
// before an action is always really shown). Keys nobody asks are ignored
// (spec Error Handling). A value that is not an object is a malformed
// InputResponses: -32602.
//
// requestState (stateless; no server-side store): AES-256-GCM sealed JSON,
// so it is opaque to the client and any change is detected. Spec "Server
// Requirements": treated as attacker-controlled, integrity-protected, and
// bound to
//   "p"  the caller: SHA-256 of the OAuth subject of the access token (stable
//        across refreshes), else of the bearer token, else "anonymous";
//   "exp" a short expiry (kStateTtlSeconds, as long as a 2025-11-25 question
//        may wait);
//   "m", "n", "a" the request: method (tools/call, prompts/get), tool or
//        prompt name, SHA-256 of the arguments;
//   "q"  per asked key, SHA-256 of the request (method + params): an answer
//        carried in the state, or given to a key the state lists, only
//        counts for the question it was given to; a changed question is
//        asked again;
//   "r"  the answers of earlier rounds (for handlers asking more than once).
// State that fails any check is rejected with -32602 before the handler
// runs. Not single-use (spec: only needed for one-time redemptions): within
// its lifetime the same caller can replay the same confirmed call, which is
// no more than calling the tool again and answering yes.
//
// Key: HMAC-SHA256(MCP_OAUTH_TOKEN_KEY, "mcp-mrtr-request-state-v1"), so
// several instances sharing the token key accept each other's state while
// a requestState can never be mistaken for an OAuth token or vice versa
// (different key, and "typ" differs). Without MCP_OAUTH_TOKEN_KEY (e.g.
// stdio) a random per-process key is used: state then works only on the
// instance that issued it, until restart.
// ============================================================================

namespace mcp_mrtr {

inline constexpr long long kStateTtlSeconds = 600;
inline constexpr std::size_t kMaxQuestions = 8;  // per call, over all rounds
inline constexpr const char* kStateType = "mrtr";
inline constexpr std::size_t kMaxStateBytes = 8192;

inline mcp_oauth::Key state_key() {
    if (auto token_key = mcp_oauth::load_key()) {
        static constexpr char kLabel[] = "mcp-mrtr-request-state-v1";
        mcp_oauth::Key out{};
        unsigned int len = 0;
        HMAC(EVP_sha256(), token_key->data(), static_cast<int>(token_key->size()),
             reinterpret_cast<const unsigned char*>(kLabel), sizeof(kLabel) - 1, out.data(), &len);
        return out;
    }
    static const mcp_oauth::Key process_key = [] {
        mcp_oauth::Key k{};
        if (RAND_bytes(k.data(), static_cast<int>(k.size())) != 1) throw std::runtime_error("RAND_bytes failed");
        return k;
    }();
    return process_key;
}

// Sealed state, "" if sealing failed or it would be too long.
inline std::string seal_state(const json& claims) {
    auto sealed = mcp_oauth::seal_with(state_key(), claims.dump());
    if (!sealed || sealed->size() > kMaxStateBytes) return "";
    return *sealed;
}

// The claims of a valid, unexpired state; null for anything else.
inline json open_state(const std::string& token, long long now) {
    if (token.empty() || token.size() > kMaxStateBytes) return nullptr;
    auto plain = mcp_oauth::open_with(state_key(), token);
    if (!plain) return nullptr;
    json claims = json::parse(*plain, nullptr, false);
    if (!claims.is_object() || claims.value("typ", "") != kStateType) return nullptr;
    auto exp = claims.find("exp");
    if (exp == claims.end() || !exp->is_number_integer() || exp->get<long long>() <= now) return nullptr;
    for (const char* k : {"q", "r"}) {
        if (!claims.contains(k) || !claims[k].is_object()) return nullptr;
    }
    return claims;
}

// Who is calling, as stored in the state (never the token itself).
inline std::string principal_of(const std::string& bearer_token, long long now) {
    if (bearer_token.empty()) return "anonymous";
    if (auto subject = mcp_oauth::subject_from_access_token(bearer_token, now)) {
        return "s:" + mcp_oauth::sha256_base64url(subject->dump());
    }
    return "t:" + mcp_oauth::sha256_base64url(bearer_token);
}

inline std::string request_digest(const std::string& method, const json& params) {
    return mcp_oauth::sha256_base64url(json::array({method, params}).dump());
}

// What a handler asks and learns during one run.
struct Round {
    std::string principal;
    std::string method;
    std::string name;
    std::string args_digest;
    json client_capabilities = json::object();  // this request's _meta capabilities
    json asked = json::object();     // key -> request digest (state, + answered in this run)
    json answers = json::object();   // key -> raw answer (state, + answered in this run)
    json responses = json::object(); // this retry's inputResponses
    json seen = json::object();      // key -> request digest, asked in this run
    int next = 0;                    // requests made in this run
    json pending = json::object();          // key -> {method, params}: the InputRequests to send
    json pending_digests = json::object();  // key -> request digest
};

// An answer from inputResponses as the handler sees it.
inline InputResult to_input_result(const std::string& method, const json& answer, const json& params) {
    if (!answer.is_object()) return InputResult{"cancel"};
    if (method == kElicitationMethod) {
        const std::string action = answer.value("action", "");
        if (action == "decline" || action == "cancel") return InputResult{action};
        if (action != "accept") return InputResult{"cancel"};
        json content = answer.contains("content") ? answer["content"] : json::object();
        const json schema = params.value("requestedSchema", json::object());
        if (!content.is_object() || !validate_tool_arguments(content, schema).empty()) return InputResult{"cancel"};
        return InputResult{"accept", std::move(content)};
    }
    if (method == kSamplingMethod) {  // CreateMessageResult
        auto role = answer.find("role");
        if (role == answer.end() || !role->is_string() || !answer.contains("content")) return InputResult{"cancel"};
        return InputResult{"accept", answer};
    }
    // roots/list: ListRootsResult
    auto roots = answer.find("roots");
    if (roots == answer.end() || !roots->is_array()) return InputResult{"cancel"};
    return InputResult{"accept", answer};
}

inline std::string auto_key(const std::string& method, int n) {
    const char* kind = method == kElicitationMethod ? "elicit" : method == kSamplingMethod ? "sample" : "roots";
    return std::string(kind) + "-" + std::to_string(n);
}

// One request of the handler: its answer, or "input_required" (added to
// round.pending), or "unsupported". Throws std::invalid_argument for an
// unknown method or a key used twice for different requests in one run
// (handler bugs; the dispatcher turns them into an internal error).
inline InputResult resolve(Round& round, const InputRequest& req) {
    if (req.method != kElicitationMethod && req.method != kSamplingMethod && req.method != kRootsMethod) {
        throw std::invalid_argument("unknown input request method: " + req.method);
    }
    ++round.next;
    const std::string key = req.key.empty() ? auto_key(req.method, round.next) : req.key;
    const std::string digest = request_digest(req.method, req.params);
    if (auto s = round.seen.find(key); s != round.seen.end() && *s != digest) {
        throw std::invalid_argument("input request key used twice: " + key);
    }
    round.seen[key] = digest;
    if (!client_supports_input(req.method, round.client_capabilities)) return InputResult{"unsupported"};

    const json* answer = nullptr;
    auto asked = round.asked.find(key);
    if (asked != round.asked.end() && *asked == digest) {  // asked before (a changed question: ask again)
        if (auto r = round.responses.find(key); r != round.responses.end()) {
            answer = &*r;
        } else if (auto a = round.answers.find(key); a != round.answers.end()) {
            answer = &*a;
        }
    } else if (asked == round.asked.end() && !req.require_asked) {  // answered up front
        if (auto r = round.responses.find(key); r != round.responses.end()) answer = &*r;
    }
    if (answer) {
        round.asked[key] = digest;
        round.answers[key] = *answer;
        return to_input_result(req.method, *answer, req.params);
    }
    round.pending[key] = {{"method", req.method}, {"params", req.params}};
    round.pending_digests[key] = digest;
    return InputResult{"input_required"};
}

inline ToolContext::InputCallback make_mrtr_input_callback(std::shared_ptr<Round> round) {
    return [round](std::vector<InputRequest> requests) -> net::awaitable<std::vector<InputResult>> {
        std::vector<InputResult> out;
        out.reserve(requests.size());
        for (const auto& req : requests) out.push_back(resolve(*round, req));
        co_return out;
    };
}

// Reads a retry's requestState + inputResponses into `round` (principal,
// method, name, args_digest already set). Returns an error message for the
// JSON-RPC error, "" when fine.
inline std::string load_retry(Round& round, const json& params, long long now) {
    if (auto it = params.find("inputResponses"); it != params.end()) {
        if (!it->is_object()) return "Invalid params: inputResponses must be an object";
        for (const auto& [key, value] : it->items()) {
            if (!value.is_object()) return "Invalid params: inputResponses[\"" + key + "\"] must be an object";
        }
        round.responses = *it;
    }
    auto st = params.find("requestState");
    if (st == params.end()) return "";
    if (!st->is_string()) return "Invalid requestState";
    json claims = open_state(st->get<std::string>(), now);
    if (claims.is_null() || claims.value("p", "") != round.principal || claims.value("m", "") != round.method ||
        claims.value("n", "") != round.name || claims.value("a", "") != round.args_digest) {
        return "Invalid or expired requestState: send the request again without it";
    }
    round.asked = claims["q"];
    round.answers = claims["r"];
    return "";
}

// The InputRequiredResult for round.pending; nullopt when nothing is
// pending, too many questions were asked or the state can't be sealed.
inline std::optional<json> input_required_result(const Round& round, long long now) {
    if (round.pending.empty()) return std::nullopt;
    json asked = round.asked;
    for (const auto& [key, digest] : round.pending_digests.items()) asked[key] = digest;
    if (asked.size() > kMaxQuestions) return std::nullopt;
    json answers = json::object();  // keep only answers to questions still asked the same way
    for (const auto& [key, value] : round.answers.items()) {
        if (asked.contains(key) && !round.pending.contains(key)) answers[key] = value;
    }
    const std::string state = seal_state({{"typ", kStateType}, {"exp", now + kStateTtlSeconds},
                                          {"p", round.principal}, {"m", round.method}, {"n", round.name},
                                          {"a", round.args_digest}, {"q", std::move(asked)}, {"r", std::move(answers)}});
    if (state.empty()) return std::nullopt;
    return json{{"resultType", "input_required"}, {"inputRequests", round.pending}, {"requestState", state}};
}

} // namespace mcp_mrtr

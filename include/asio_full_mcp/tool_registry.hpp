// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "client_input.hpp"
#include "request_context.hpp"
#include "shutdown_coordinator.hpp"

#include <atomic>
#include <stdexcept>

// ============================================================================
// Tools
//
// ToolDefinition: what a plugin registers (name, description, inputSchema,
// whether it streams progress, the handler coroutine, annotations, required
// client capabilities). MissingRequiredClientCapability: thrown by a handler
// that needs a capability the client did not declare.
// ToolRegistry: the registered tools; changes fire list_changed.
// Not thread-safe: register at startup (see docs/extending.md).
// ToolMiddleware: optional code around every tool call (add_middleware()).
// ToolContext: what a handler gets about the current call - request id,
// shutdown flag, report_progress(), questions to the client (elicit(),
// sample(), list_roots(), ask(); client_input.hpp), log(), MCP session id,
// bearer token and the request context (protocol revision, client
// capabilities/info, log level). Prompt handlers get one too.
// ============================================================================

class ToolContext {
public:
    using ProgressCallback = std::function<net::awaitable<void>(double progress, double total, std::string message)>;
    // 2025-11-25 sessions: sends elicitation/create and waits for the answer.
    using ElicitCallback = std::function<net::awaitable<ElicitResult>(std::string message, json requested_schema)>;
    // 2025-11-25 sessions: sends `method` (sampling/createMessage with
    // CreateMessageRequest params, or roots/list) to the client and waits for
    // the answer. Only used for methods the client declared (can_ask()).
    using ClientRequestCallback = std::function<net::awaitable<InputResult>(std::string method, json params)>;
    // 2026-07-28: answers the requests from the retry, or marks them open
    // (multi round-trip requests, input_required.hpp). One result per request.
    using InputCallback = std::function<net::awaitable<std::vector<InputResult>>(std::vector<InputRequest> requests)>;
    // Sends one notifications/message for this call (no filtering: log()
    // filters by request().log_level first).
    using LogCallback = std::function<net::awaitable<void>(LogLevel level, json data, std::string logger)>;

    ToolContext(
        json request_id,
        const ShutdownCoordinator& shutdown,
        ProgressCallback on_progress = nullptr,
        std::string session_id = "",
        std::string bearer_token = "",
        ElicitCallback on_elicit = nullptr,
        RequestContext request = {},
        LogCallback on_log = nullptr,
        InputCallback on_input = nullptr,
        ClientRequestCallback on_client_request = nullptr
    )
        : request_(std::move(request)),
          request_id_(std::move(request_id)),
          shutdown_(shutdown),
          on_progress_(std::move(on_progress)),
          session_id_(std::move(session_id)),
          bearer_token_(std::move(bearer_token)),
          on_elicit_(std::move(on_elicit)),
          on_log_(std::move(on_log)),
          on_input_(std::move(on_input)),
          on_client_request_(std::move(on_client_request)) {}

    const json& request_id() const noexcept { return request_id_; }

    // Who is asking, for this request (request_context.hpp): the protocol
    // revision it is served under, the client's capabilities and info, from
    // the request's _meta (2026-07-28) or from the session's `initialize`
    // (2025-11-25 and earlier). Same object for both revisions.
    const RequestContext& request() const noexcept { return request_; }
    bool is_shutting_down() const noexcept { return shutdown_.is_shutting_down(); }

    // The MCP transport-level session identifier (Mcp-Session-Id for HTTP,
    // or a per-connection synthetic id for WebSocket/stdio) that this tool
    // call was made under. Used by plugins that need
    // to keep per-user/per-session credentials or tokens isolated from
    // other concurrently-connected clients. May be empty if the transport
    // has no concept of sessions (e.g. stateless HTTP).
    const std::string& session_id() const noexcept { return session_id_; }

    // The raw value of an "Authorization: Bearer <token>" HTTP request
    // header (with the "Bearer " prefix already stripped), if present on
    // the transport-level request that triggered this tool call. Used by
    // plugins that authenticate callers via an
    // opaque bearer token rather than tool arguments. Empty if no such
    // header was present (e.g. stdio transport, or HTTP request without
    // an Authorization header).
    const std::string& bearer_token() const noexcept { return bearer_token_; }

    // Sends notifications/progress for this call, but only when the client
    // asked for it: the request carries params._meta.progressToken (any
    // revision, any transport), which the notification echoes with its exact
    // JSON type. Without a token this is a no-op and the call runs normally.
    // `progress` must increase with each call; a value that does not is
    // dropped.
    net::awaitable<void> report_progress(double progress, double total, std::string message) const {
        if (on_progress_) {
            co_await on_progress_(progress, total, std::move(message));
        }
    }

    // Questions to the client: a form for the user (elicit), a completion by
    // the client's LLM (sample), the client's roots (list_roots), or several
    // at once (ask). The library picks the mechanism per request:
    //   - 2026-07-28: multi round-trip requests (InputRequiredResult), for
    //     tools/call and prompts/get. The first run gets "input_required" for
    //     every open question and must return without acting; the library
    //     sends all open questions of the run in one InputRequiredResult and
    //     the retry runs the handler again, which now gets the answers.
    //     Available per method when this request's _meta clientCapabilities
    //     declare it (form elicitation, sampling, roots).
    //   - 2025-11-25 and earlier (session): elicit() sends elicitation/create
    //     and sample() sends sampling/createMessage in the middle of the call
    //     and waits for the answer (up to 10 minutes); each needs the
    //     client's capability from initialize (form elicitation, sampling)
    //     and a transport that can carry it (HTTP with sessions, stdio,
    //     WebSocket), tools/call only. list_roots() gets "unsupported" there
    //     (server-to-client roots/list for sessions is not implemented), as
    //     does every question from a prompt.
    // Otherwise "unsupported" at once. Ask before changing anything: in
    // 2026-07-28 everything before the question runs again on the retry.
    // `key` names the question in 2026-07-28 (InputRequest); "" = numbered.

    // Whether a question with this method (kElicitationMethod,
    // kSamplingMethod, kRootsMethod) can be asked on this request.
    bool can_ask(std::string_view method) const {
        if (on_input_) return client_supports_input(method, request_.client_capabilities);
        if (method == kElicitationMethod) return static_cast<bool>(on_elicit_);
        // 2025-11-25: sampling and roots only if the session declared them.
        return (method == kSamplingMethod || method == kRootsMethod) && on_client_request_ &&
               client_supports_input(method, request_.client_capabilities);
    }
    bool can_elicit() const { return can_ask(kElicitationMethod); }

    // Several questions at once (one round trip in 2026-07-28; one after the
    // other in 2025-11-25). One result per request, in order.
    net::awaitable<std::vector<InputResult>> ask(std::vector<InputRequest> requests) const {
        if (on_input_) co_return co_await on_input_(std::move(requests));
        std::vector<InputResult> out;
        out.reserve(requests.size());
        for (auto& req : requests) {
            if (req.method == kElicitationMethod && on_elicit_) {
                out.push_back(co_await on_elicit_(req.params.value("message", std::string()),
                                                  req.params.value("requestedSchema", json::object())));
            } else if (req.method != kElicitationMethod && can_ask(req.method)) {
                out.push_back(co_await on_client_request_(req.method, std::move(req.params)));
            } else {
                out.push_back(InputResult{"unsupported"});
            }
        }
        co_return out;
    }

    // `requested_schema`: a flat JSON object schema of the fields to fill in
    // (string, number, integer, boolean, enum); an accepted answer matches it.
    net::awaitable<ElicitResult> elicit(std::string message, json requested_schema, std::string key = "") const {
        co_return co_await ask_one(InputRequest::elicitation(std::move(message), std::move(requested_schema), std::move(key)));
    }
    // `params`: CreateMessageRequest params; accepted content = CreateMessageResult.
    net::awaitable<InputResult> sample(json params, std::string key = "") const {
        co_return co_await ask_one(InputRequest::sampling(std::move(params), std::move(key)));
    }
    // Accepted content = ListRootsResult ({"roots": [...]}).
    net::awaitable<InputResult> list_roots(std::string key = "") const {
        co_return co_await ask_one(InputRequest::roots(std::move(key)));
    }

    // Sends a log message to the client (notifications/message: `level`,
    // `data` = any JSON, e.g. a string; `logger` = optional name of the
    // component), but only when the client asked for log messages at this
    // level or above:
    //   - 2025-11-25 and earlier: the session's logging/setLevel; a session
    //     that never sent it gets none;
    //   - 2026-07-28: this request's _meta "io.modelcontextprotocol/logLevel";
    //     a request without it gets none.
    // Otherwise a no-op. Messages travel like progress: on the call's own
    // response stream (HTTP: the tools/call response becomes an event stream
    // on the first message; stdio/WebSocket: the connection). Never put
    // secrets or personal data in log messages.
    net::awaitable<void> log(LogLevel level, json data, std::string logger = "") const {
        if (!on_log_ || !request_.log_level || level < *request_.log_level) co_return;
        co_await on_log_(level, std::move(data), std::move(logger));
    }

private:
    RequestContext request_;
    json request_id_;
    const ShutdownCoordinator& shutdown_;
    ProgressCallback on_progress_;
    std::string session_id_;
    std::string bearer_token_;
    ElicitCallback on_elicit_;
    LogCallback on_log_;
    InputCallback on_input_;
    ClientRequestCallback on_client_request_;

    net::awaitable<InputResult> ask_one(InputRequest request) const {
        std::vector<InputRequest> one;
        one.push_back(std::move(request));
        auto results = co_await ask(std::move(one));
        co_return results.empty() ? InputResult{"cancel"} : std::move(results.front());
    }
};



using ToolHandler = std::function<net::awaitable<json>(const json& args, const ToolContext& ctx)>;

// Hints for clients about what a tool does (MCP tool annotations). Clients
// use them e.g. to ask the user before a call that changes something:
// ChatGPT treats a tool without read_only = true as a write action. Unset
// hints are left out; the spec defaults are read_only false, destructive
// true, idempotent false, open_world true.
struct ToolAnnotations {
    std::string title;                 // human-readable name, e.g. "List devices"
    std::optional<bool> read_only;     // never changes anything
    std::optional<bool> destructive;   // may cause harm or irreversible change (if not read-only)
    std::optional<bool> idempotent;    // calling twice with the same arguments = calling once
    std::optional<bool> open_world;    // talks to things outside this server (cloud, devices)

    // The "annotations" object for tools/list; empty when nothing is set.
    json to_json() const {
        json out = json::object();
        if (!title.empty()) out["title"] = title;
        if (read_only) out["readOnlyHint"] = *read_only;
        if (destructive) out["destructiveHint"] = *destructive;
        if (idempotent) out["idempotentHint"] = *idempotent;
        if (open_world) out["openWorldHint"] = *open_world;
        return out;
    }
};

struct ToolDefinition {
    std::string name;
    std::string description;
    json input_schema;
    bool streams_progress = false;
    ToolHandler handler;
    ToolAnnotations annotations = {};
    // Client capabilities the tool can't run without, as a ClientCapabilities
    // object, e.g. {{"sampling", json::object()}}. Checked by top-level name
    // against what the client declared (2026-07-28: this request's _meta
    // clientCapabilities; older revisions: `initialize`) before the handler
    // runs; a missing one gets MissingRequiredClientCapabilityError (-32021,
    // data.requiredCapabilities = the missing entries; HTTP 400 for
    // 2026-07-28). Empty (default): no requirement.
    json required_client_capabilities = json::object();
};

// The entries of `required` (a ClientCapabilities object) whose top-level
// name is not declared in `declared`; {} if the client has them all.
inline json missing_client_capabilities(const json& required, const json& declared) {
    json missing = json::object();
    if (!required.is_object()) return missing;
    for (const auto& [name, value] : required.items()) {
        if (!declared.is_object() || !declared.contains(name)) missing[name] = value;
    }
    return missing;
}

// Thrown by a tool handler that needs a client capability only in some cases
// (e.g. for one argument value), after checking
// missing_client_capabilities(..., ctx.request().client_capabilities). The
// dispatcher answers MissingRequiredClientCapabilityError (-32021) with
// data.requiredCapabilities = `required`, like for
// ToolDefinition::required_client_capabilities. Throw before acting and
// before reporting progress: a call whose progress stream has started
// already gets the error on that stream (HTTP 200).
class MissingRequiredClientCapability : public std::runtime_error {
public:
    explicit MissingRequiredClientCapability(json required)
        : std::runtime_error("missing required client capability"), required_(std::move(required)) {}

    const json& required() const noexcept { return required_; }

private:
    json required_;
};

// ---------------------------------------------------------------------------
// Tool-call middleware (opt-in): code that runs around every tools/call, for
// behaviour shared by all tools (logging, timing, counting, access checks).
//
//   state.tools.add_middleware(
//       [](ToolCallInfo call, const ToolContext& ctx, ToolNext next) -> net::awaitable<json> {
//           // before the tool (may change call.arguments)
//           json result = co_await next(std::move(call), ctx);
//           // after the tool (may change the result)
//           co_return result;
//       });
//
// - Order: registration order, the first added is the outermost.
// - Runs after the tool lookup, the required-capability check and the
//   inputSchema validation: unknown tools and invalid arguments never reach
//   middleware. Arguments a middleware changes are NOT validated again.
// - Short-circuit: return a result without calling next (e.g.
//   ToolRegistry::make_text_result("denied", true)); the tool does not run.
// - Exceptions thrown by a middleware are handled like exceptions from the
//   tool (JSON-RPC error, e.g. -32603 Internal error).
// - Statistics count the final result the chain returns.
// - Progress and log messages go through ctx unchanged; the code after
//   next() runs once the tool has returned its final result.
// - 2026-07-28 multi round-trip requests: every retry of the client is a new
//   call through the whole chain. When the tool has open questions, the
//   library replaces whatever the chain returned by the InputRequiredResult.
// - Who is calling: ctx.request() (protocol revision, client info and
//   capabilities), ctx.session_id(), ctx.bearer_token().
// - Add middleware at startup (e.g. from a plugin function), before the
//   first tool call: add_middleware() throws std::logic_error afterwards.
//   Without middleware the handler is called directly, as before.
// ---------------------------------------------------------------------------

struct ToolDefinition;

// The call a middleware sees: which tool, and its (already validated)
// arguments. Passed by value; change `arguments` and hand it to next().
struct ToolCallInfo {
    const ToolDefinition* tool = nullptr;  // never null
    json arguments;

    const std::string& name() const;
};

// The rest of the chain: the next middleware, or the tool itself.
using ToolNext = std::function<net::awaitable<json>(ToolCallInfo call, const ToolContext& ctx)>;
using ToolMiddleware = std::function<net::awaitable<json>(ToolCallInfo call, const ToolContext& ctx, ToolNext next)>;

inline const std::string& ToolCallInfo::name() const { return tool->name; }

class ToolRegistry {
public:
    using ChangeCallback = std::function<void()>;

    // Installs a callback invoked after the tool set changes (register or
    // remove). Used to emit notifications/tools/list_changed.
    void set_change_callback(ChangeCallback cb) {
        on_changed_ = std::move(cb);
    }

    void register_tool(ToolDefinition def) {
        std::string name = def.name;
        if (tools_.find(name) == tools_.end()) {
            order_.push_back(name);
        }
        tools_[std::move(name)] = std::move(def);
        notify_changed();
    }

    // Removes a previously registered tool by name. Returns true if a tool
    // was actually removed.
    bool remove_tool(const std::string& name) {
        if (tools_.erase(name) == 0) {
            return false;
        }
        order_.erase(std::remove(order_.begin(), order_.end(), name), order_.end());
        notify_changed();
        return true;
    }


    const ToolDefinition* find_tool(const std::string& name) const {
        auto it = tools_.find(name);
        return (it != tools_.end()) ? &it->second : nullptr;
    }

    // Adds a middleware around every tool call (see ToolMiddleware above).
    // Throws std::logic_error once a tool has been called.
    void add_middleware(ToolMiddleware middleware) {
        if (called_.load(std::memory_order_relaxed)) {
            throw std::logic_error("add_middleware: tools have already been called; add middleware at startup");
        }
        middleware_.push_back(std::move(middleware));
    }

    bool has_middleware() const noexcept { return !middleware_.empty(); }

    // Runs `tool` with `args` through the middleware chain (used by the
    // dispatcher after argument validation). Without middleware this is the
    // plain handler call.
    net::awaitable<json> call_tool(const ToolDefinition& tool, json args, const ToolContext& ctx) const {
        called_.store(true, std::memory_order_relaxed);
        if (middleware_.empty()) co_return co_await tool.handler(args, ctx);
        co_return co_await run_chain(0, ToolCallInfo{&tool, std::move(args)}, ctx);
    }

    json list_tools_json() const {
        json arr = json::array();
        for (const auto& name : order_) {
            const auto& def = tools_.at(name);
            json tool = {
                {"name", def.name},
                {"description", def.description},
                {"inputSchema", def.input_schema}
            };
            if (!def.annotations.title.empty()) tool["title"] = def.annotations.title;  // spec 2025-06-18+
            if (json a = def.annotations.to_json(); !a.empty()) tool["annotations"] = std::move(a);
            arr.push_back(std::move(tool));
        }
        return arr;
    }

    static json make_text_result(std::string text, bool is_error = false) {
        json res = {
            {"content", json::array({
                {{"type", "text"}, {"text", std::move(text)}}
            })}
        };
        if (is_error) {
            res["isError"] = true;
        }
        return res;
    }

private:
    void notify_changed() const {
        if (on_changed_) on_changed_();
    }

    // Arguments by value: the frame outlives the caller's temporaries.
    net::awaitable<json> run_chain(std::size_t index, ToolCallInfo call, const ToolContext& ctx) const {
        if (index == middleware_.size()) co_return co_await call.tool->handler(call.arguments, ctx);
        ToolNext next = [this, index](ToolCallInfo c, const ToolContext& x) {
            return run_chain(index + 1, std::move(c), x);
        };
        co_return co_await middleware_[index](std::move(call), ctx, std::move(next));
    }

    std::vector<std::string> order_;
    std::unordered_map<std::string, ToolDefinition> tools_;
    ChangeCallback on_changed_;
    std::vector<ToolMiddleware> middleware_;
    mutable std::atomic<bool> called_{false};
};


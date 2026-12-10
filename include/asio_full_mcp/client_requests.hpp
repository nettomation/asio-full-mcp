// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "client_input.hpp"  // client_supports_form_elicitation()

#include <boost/asio/experimental/concurrent_channel.hpp>

// ============================================================================
// Requests from the server to the client (MCP elicitation/create)
//
// MCP lets the server ask the client something in the middle of a tool call.
// The server sends a JSON-RPC request with its own id; the client's answer
// arrives later as a JSON-RPC response - on HTTP even on a different
// connection (a new POST /mcp), handled on another thread. This registry
// connects the two: open() reserves an id and a one-message channel the
// waiting tool call receives from; deliver() hands a response to it. A
// response only counts from the same MCP session that was asked, so one
// client can't answer another client's question. Thread-safe.
// ============================================================================

class PendingClientRequests {
public:
    using Channel = net::experimental::concurrent_channel<void(boost::system::error_code, json)>;

    struct Ticket {
        std::string id;                    // JSON-RPC id of our request
        std::shared_ptr<Channel> channel;  // receives the client's response message
    };

    Ticket open(const std::string& session_id, net::any_io_executor executor) const {
        auto channel = std::make_shared<Channel>(executor, 1);
        std::lock_guard<std::mutex> lock(mutex_);
        std::string id = "srv-" + std::to_string(++next_id_);
        pending_[id] = Entry{session_id, channel};
        return {id, channel};
    }

    // A JSON-RPC response from the client (has "id" and "result" or
    // "error"). True if it answered one of our open requests of this session.
    bool deliver(const std::string& session_id, const json& message) const {
        auto id = message.find("id");
        if (id == message.end() || !id->is_string()) return false;
        std::shared_ptr<Channel> channel;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = pending_.find(id->get<std::string>());
            if (it == pending_.end() || it->second.session_id != session_id) return false;
            channel = std::move(it->second.channel);
            pending_.erase(it);
        }
        return channel->try_send(boost::system::error_code{}, message);
    }

    // Forgets a request (answered, timed out, or the call ended).
    void close(const std::string& id) const {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.erase(id);
    }

    // The session is gone (e.g. stdin closed): every request still waiting
    // for its answer ends now; the waiting tool calls see "cancel".
    void cancel_session(const std::string& session_id) const {
        std::vector<std::shared_ptr<Channel>> channels;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto it = pending_.begin(); it != pending_.end();) {
                if (it->second.session_id == session_id) {
                    channels.push_back(std::move(it->second.channel));
                    it = pending_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& channel : channels) channel->close();
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return pending_.size();
    }

private:
    struct Entry {
        std::string session_id;
        std::shared_ptr<Channel> channel;
    };
    mutable std::mutex mutex_;
    mutable std::uint64_t next_id_ = 0;
    mutable std::unordered_map<std::string, Entry> pending_;
};

// True for a JSON-RPC response (an answer to a request we sent), as opposed
// to a request or notification from the client.
inline bool is_rpc_response(const json& message) {
    return message.is_object() && !message.contains("method") && message.contains("id") &&
           (message.contains("result") || message.contains("error"));
}

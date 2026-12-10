// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

// ============================================================================
// MCP protocol revisions
//
// initialize: the client names the revision it wants; the server answers
// with the same one if it speaks it, otherwise with its newest
// (negotiate_protocol_version). Over HTTP, clients then send the agreed
// revision in the MCP-Protocol-Version header (spec 2025-06-18 and later);
// an unsupported value gets 400, a missing header means 2025-03-26.
// The newer revisions only add optional features, so one implementation
// serves them all.
// ============================================================================

// Newest first.
inline constexpr std::array<std::string_view, 4> kSupportedProtocolVersions = {
    "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

inline constexpr std::string_view kLatestProtocolVersion = kSupportedProtocolVersions.front();

// What an HTTP client without an MCP-Protocol-Version header speaks (spec).
inline constexpr std::string_view kDefaultProtocolVersion = "2025-03-26";

inline constexpr std::string_view kProtocolVersionHeader = "MCP-Protocol-Version";

inline bool is_supported_protocol_version(std::string_view version) {
    return std::find(kSupportedProtocolVersions.begin(), kSupportedProtocolVersions.end(), version) !=
           kSupportedProtocolVersions.end();
}

// The revision to answer `initialize` with.
inline std::string negotiate_protocol_version(std::string_view requested) {
    return std::string(is_supported_protocol_version(requested) ? requested : kLatestProtocolVersion);
}

// ----------------------------------------------------------------------------
// Revision 2026-07-28 ("modern" in the spec's terms; the revisions above are
// "legacy": they open a session with `initialize`). There is no handshake:
// every request names its revision in
// params._meta["io.modelcontextprotocol/protocolVersion"] (spec: basic/versioning,
// schema RequestMetaObject). This server is "dual-era": a request carrying
// that key is served per request (request_context_parse.hpp), one without it keeps
// the session-based behaviour.
// ----------------------------------------------------------------------------

inline constexpr std::string_view kModernProtocolVersion = "2026-07-28";

// DiscoverResult.supportedVersions and UnsupportedProtocolVersionError
// data.supported: the newest revision of each era, newest first. Older
// legacy revisions still work through `initialize` (list above).
inline constexpr std::array<std::string_view, 2> kAdvertisedProtocolVersions = {
    kModernProtocolVersion, kLatestProtocolVersion};

// "2025-11-25, 2025-06-18, ..." for error messages.
inline std::string supported_protocol_versions_text() {
    std::string out;
    for (auto v : kSupportedProtocolVersions) out += (out.empty() ? "" : ", ") + std::string(v);
    return out;
}

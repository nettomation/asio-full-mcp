// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "http_sse.hpp"

std::string format_http_chunk(std::string_view payload) {
    std::ostringstream oss;
    oss << std::hex << payload.size() << "\r\n" << payload << "\r\n";
    return oss.str();
}

http::response<http::empty_body> sse_response_header(unsigned int http_version) {
    http::response<http::empty_body> res{http::status::ok, http_version};
    res.set(http::field::server, kServerName);
    res.set(http::field::content_type, "text/event-stream");
    res.set(http::field::cache_control, "no-cache");
    return res;
}

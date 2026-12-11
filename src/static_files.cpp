// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/static_files.hpp"
#include "asio_full_mcp/env.hpp"
#include "asio_full_mcp/utc_time.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>

// ============================================================================
// Static files from a folder on disk (static_files.hpp has the rules)
// ============================================================================

namespace asio_full_mcp {

namespace fs = std::filesystem;

namespace {

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Percent-decoding of a path (unlike a query, "+" stays "+"). nullopt for a
// malformed escape.
std::optional<std::string> percent_decode_path(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') {
            out += s[i];
            continue;
        }
        if (i + 2 >= s.size() || hex_value(s[i + 1]) < 0 || hex_value(s[i + 2]) < 0) return std::nullopt;
        out += static_cast<char>(hex_value(s[i + 1]) * 16 + hex_value(s[i + 2]));
        i += 2;
    }
    return out;
}

fs::path path_from_utf8(std::string_view s) {
    // std::u8string: interpreted as UTF-8 on every platform (wide paths on Windows).
    std::u8string u8(s.size(), u8'\0');
    std::transform(s.begin(), s.end(), u8.begin(), [](char c) { return static_cast<char8_t>(c); });
    return fs::path(u8);
}

std::string utf8_string(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}
std::string utf8_name(const fs::path& p) { return utf8_string(p.filename()); }

// `p` is `root` or lies below it; both canonical. Returns the components
// below the root through `below` (may be empty).
bool within_root(const fs::path& p, const fs::path& root, fs::path* below) {
    auto r = root.begin();
    auto q = p.begin();
    for (; r != root.end(); ++r, ++q) {
        if (r->empty()) continue;  // a trailing separator of the root
        if (q == p.end() || *q != *r) return false;
    }
    if (below) {
        below->clear();
        for (; q != p.end(); ++q) *below /= *q;
    }
    return true;
}

// No component below the root may start with "." (also catches a symlink
// inside the folder that points at a dotfile of the folder).
bool has_hidden_component(const fs::path& below) {
    for (const auto& part : below) {
        const auto s = part.u8string();
        if (!s.empty() && s.front() == u8'.') return true;
    }
    return false;
}

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (auto& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// HTTP-date (RFC 9110 IMF-fixdate), independent of the C locale.
std::string http_date(std::time_t t) {
    static constexpr std::array<const char*, 7> kDays = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static constexpr std::array<const char*, 12> kMonths = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::tm tm = utc_tm(t);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s, %02d %s %04d %02d:%02d:%02d GMT", kDays[static_cast<std::size_t>(tm.tm_wday % 7)],
                  tm.tm_mday, kMonths[static_cast<std::size_t>(tm.tm_mon % 12)], tm.tm_year + 1900, tm.tm_hour,
                  tm.tm_min, tm.tm_sec);
    return buf;
}

// file_time_type -> time_t. C++20 file_clock::to_sys where the standard
// library has it; otherwise the usual now()-difference approximation.
template <typename Clock = fs::file_time_type::clock>
std::time_t to_time_t(fs::file_time_type t) {
    if constexpr (requires { Clock::to_sys(t); }) {
        return std::chrono::system_clock::to_time_t(
            std::chrono::time_point_cast<std::chrono::system_clock::duration>(Clock::to_sys(t)));
    } else {
        const auto sys = std::chrono::system_clock::now() +
            std::chrono::duration_cast<std::chrono::system_clock::duration>(t - Clock::now());
        return std::chrono::system_clock::to_time_t(sys);
    }
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// If-None-Match against our (weak) ETag, weak comparison (RFC 9110 13.1.2).
bool etag_matches(std::string_view header, std::string_view etag) {
    auto opaque = [](std::string_view t) { return t.starts_with("W/") ? t.substr(2) : t; };
    while (!header.empty()) {
        const auto comma = header.find(',');
        const std::string_view item = trim(header.substr(0, comma));
        header = comma == std::string_view::npos ? std::string_view{} : header.substr(comma + 1);
        if (item == "*" || (!item.empty() && opaque(item) == opaque(etag))) return true;
    }
    return false;
}

struct CachedFile {
    std::uintmax_t size = 0;
    fs::file_time_type mtime;
    std::shared_ptr<const std::string> body;
};

class StaticFileServer {
public:
    StaticFileServer(fs::path root, StaticFileOptions options, const HttpRouteRegistry* routes)
        : root_(std::move(root)), options_(std::move(options)), routes_(routes) {}

    HttpResponse serve(const HttpRouteRequest& r) {
        const auto method = r.req.method();
        if (method != http::verb::get && method != http::verb::head) {
            return method_not_allowed(r.req.version(), "GET, HEAD", "");
        }
        try {
            return serve_path(r);
        } catch (const std::exception&) {
            // e.g. a path that is not valid UTF-8 on Windows
            return not_found(r);
        }
    }

private:
    HttpResponse not_found(const HttpRouteRequest& r) const {
        if (routes_) return endpoint_not_found(r.req.version(), *routes_);
        return text_response(r.req.version(), http::status::not_found, "Not found");
    }

    // The canonical file to serve, or nullopt (404). Sets `redirect_to_dir`
    // for a directory requested without its trailing "/".
    std::optional<fs::path> resolve(const HttpRouteRequest& r, bool& redirect_to_dir) const {
        redirect_to_dir = false;
        if (r.path.starts_with("//")) return std::nullopt;
        const auto rel = static_relative_path(r.subpath);
        if (!rel) return std::nullopt;
        std::error_code ec;
        fs::path p = fs::weakly_canonical(root_ / *rel, ec);
        fs::path below;
        if (ec || !within_root(p, root_, &below) || has_hidden_component(below)) return std::nullopt;
        auto st = fs::status(p, ec);
        if (ec) return std::nullopt;
        if (fs::is_directory(st)) {
            if (!r.path.ends_with('/')) {
                redirect_to_dir = true;
                return p;
            }
            p = fs::weakly_canonical(p / "index.html", ec);
            if (ec || !within_root(p, root_, &below) || has_hidden_component(below)) return std::nullopt;
            st = fs::status(p, ec);
            if (ec) return std::nullopt;
        }
        if (!fs::is_regular_file(st)) return std::nullopt;
        return p;
    }

    HttpResponse serve_path(const HttpRouteRequest& r) {
        bool redirect_to_dir = false;
        const auto file = resolve(r, redirect_to_dir);
        if (!file) return not_found(r);
        if (redirect_to_dir) {
            // "/docs" -> "/docs/", so relative links in its index.html work.
            const std::string_view target = r.req.target();
            const auto q = target.find('?');
            std::string location = std::string(r.path) + "/";
            if (q != std::string_view::npos) location += target.substr(q);
            return redirect(r.req.version(), http::status::moved_permanently, location);
        }

        std::error_code ec;
        const std::uintmax_t size = fs::file_size(*file, ec);
        if (ec) return not_found(r);
        const auto mtime = fs::last_write_time(*file, ec);
        if (ec) return not_found(r);
        if (size > options_.max_file_bytes) {
            if (!warned_too_big_.exchange(true)) {  // once, so requests can't flood the log
                std::cerr << "Static file not served, larger than " << options_.max_file_bytes
                          << " bytes (MCP_STATIC_MAX_FILE_BYTES): " << utf8_name(*file) << "\n";
            }
            return not_found(r);
        }

        // Weak: size and modification time (the raw clock ticks, as unsigned hex), not a content hash.
        char mtime_hex[24];
        const auto ticks = static_cast<unsigned long long>(mtime.time_since_epoch().count());
        const auto conv = std::to_chars(mtime_hex, mtime_hex + sizeof mtime_hex, ticks, 16);
        const std::string etag = "W/\"" + std::to_string(size) + "-" + std::string(mtime_hex, conv.ptr) + "\"";
        const std::string last_modified = http_date(to_time_t(mtime));
        const std::string_view type = static_content_type(utf8_name(*file));

        auto headers = [&](HttpResponse& res) {
            res.set(http::field::cache_control, options_.cache_control);
            res.set(http::field::etag, etag);
            res.set(http::field::last_modified, last_modified);
            res.set("X-Content-Type-Options", "nosniff");
        };

        const auto inm = r.req.find(http::field::if_none_match);
        const auto ims = r.req.find(http::field::if_modified_since);
        const bool not_modified = inm != r.req.end()
            ? etag_matches(inm->value(), etag)
            : (ims != r.req.end() && trim(ims->value()) == last_modified);
        if (not_modified) {
            HttpResponse res = text_response(r.req.version(), http::status::not_modified);
            headers(res);
            return res;
        }

        HttpResponse res = text_response(r.req.version(), http::status::ok);
        res.set(http::field::content_type, type);
        headers(res);
        if (r.req.method() == http::verb::head) {
            // No body; the transport keeps this Content-Length for HEAD.
            res.content_length(size);
            return res;
        }
        auto body = read(*file, size, mtime);
        if (!body) return not_found(r);
        res.body() = *body;
        return res;
    }

    // The file's contents, from the cache when size and mtime still match.
    std::shared_ptr<const std::string> read(const fs::path& file, std::uintmax_t size, fs::file_time_type mtime) {
        bool cacheable = options_.cache_bytes > 0 && size <= options_.cache_max_file_bytes &&
                               size <= options_.cache_bytes;
        if (cacheable) {
            std::lock_guard lock(mutex_);
            const auto it = cache_.find(file);
            if (it != cache_.end() && it->second.size == size && it->second.mtime == mtime) return it->second.body;
        }

        std::ifstream in(file, std::ios::binary);
        if (!in) return nullptr;
        auto body = std::make_shared<std::string>(static_cast<std::size_t>(size), '\0');
        in.read(body->data(), static_cast<std::streamsize>(size));
        body->resize(static_cast<std::size_t>(in.gcount()));  // the file may have shrunk meanwhile
        if (body->size() != size) cacheable = false;
        std::shared_ptr<const std::string> result = std::move(body);

        if (cacheable) {
            std::lock_guard lock(mutex_);
            if (auto it = cache_.find(file); it != cache_.end()) {
                cached_bytes_ -= it->second.body->size();
                cache_.erase(it);
                order_.erase(std::remove(order_.begin(), order_.end(), file), order_.end());
            }
            // Oldest entries out until the new one fits.
            while (cached_bytes_ + size > options_.cache_bytes && !order_.empty()) {
                const auto old = cache_.find(order_.front());
                if (old != cache_.end()) {
                    cached_bytes_ -= old->second.body->size();
                    cache_.erase(old);
                }
                order_.pop_front();
            }
            cache_[file] = CachedFile{size, mtime, result};
            order_.push_back(file);
            cached_bytes_ += size;
        }
        return result;
    }

    const fs::path root_;
    const StaticFileOptions options_;
    const HttpRouteRegistry* routes_;
    std::mutex mutex_;
    std::map<fs::path, CachedFile> cache_;
    std::deque<fs::path> order_;  // insertion order, for eviction
    std::uintmax_t cached_bytes_ = 0;
    std::atomic<bool> warned_too_big_{false};
};

} // namespace

StaticFileOptions static_file_options_from_env() {
    StaticFileOptions options;
    const long max_age = env_long("MCP_STATIC_MAX_AGE", -1, 0);
    if (max_age >= 0) options.cache_control = "public, max-age=" + std::to_string(max_age);
    options.max_file_bytes = static_cast<std::uintmax_t>(
        env_long("MCP_STATIC_MAX_FILE_BYTES", static_cast<long>(options.max_file_bytes), 0));
    options.cache_bytes = static_cast<std::uintmax_t>(
        env_long("MCP_STATIC_CACHE_BYTES", static_cast<long>(options.cache_bytes), 0));
    return options;
}

std::string_view static_content_type(std::string_view file_name) {
    static const std::map<std::string, std::string_view, std::less<>> kTypes = {
        {"html", "text/html; charset=utf-8"},
        {"htm", "text/html; charset=utf-8"},
        {"css", "text/css; charset=utf-8"},
        {"js", "text/javascript; charset=utf-8"},
        {"mjs", "text/javascript; charset=utf-8"},
        {"json", "application/json"},
        {"map", "application/json"},
        {"svg", "image/svg+xml"},
        {"png", "image/png"},
        {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"},
        {"gif", "image/gif"},
        {"webp", "image/webp"},
        {"ico", "image/x-icon"},
        {"txt", "text/plain; charset=utf-8"},
        {"xml", "application/xml"},
        {"wasm", "application/wasm"},
        {"woff", "font/woff"},
        {"woff2", "font/woff2"},
        {"pdf", "application/pdf"},
    };
    const auto slash = file_name.find_last_of("/\\");
    if (slash != std::string_view::npos) file_name.remove_prefix(slash + 1);
    const auto dot = file_name.rfind('.');
    if (dot != std::string_view::npos && dot > 0) {
        if (auto it = kTypes.find(lower_ascii(file_name.substr(dot + 1))); it != kTypes.end()) return it->second;
    }
    return "application/octet-stream";
}

std::optional<fs::path> static_relative_path(std::string_view raw_subpath) {
    const auto decoded = percent_decode_path(raw_subpath);
    if (!decoded) return std::nullopt;
    const std::string_view s = *decoded;
    if (!s.empty() && s.front() == '/') return std::nullopt;  // absolute ("%2Fetc/passwd")
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        // NUL and control characters, Windows separators, drive letters ("C:")
        // and NTFS alternate data streams ("file:stream").
        if (u < 0x20 || u == 0x7f || c == '\\' || c == ':') return std::nullopt;
    }
    fs::path rel;
    std::string_view rest = s;
    while (!rest.empty()) {
        const auto slash = rest.find('/');
        const std::string_view segment = rest.substr(0, slash);
        rest = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
        if (segment.empty()) continue;                // "a//b"
        if (segment.front() == '.') return std::nullopt;  // ".", "..", ".git", ".env"
        rel /= path_from_utf8(segment);
    }
    if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory()) return std::nullopt;
    return rel;
}

HttpRouteHandler static_files_route(const fs::path& root, StaticFileOptions options,
                                    const HttpRouteRegistry* routes_for_404) {
    std::error_code ec;
    const fs::path canonical_root = fs::canonical(root, ec);
    if (ec || !fs::is_directory(canonical_root, ec)) {
        throw std::invalid_argument("static files: not a directory: " + utf8_string(root));
    }
    auto server = std::make_shared<StaticFileServer>(canonical_root, std::move(options), routes_for_404);
    return [server](const HttpRouteRequest& r) -> net::awaitable<HttpResponse> { co_return server->serve(r); };
}

void register_static_dir(HttpRouteRegistry& routes, std::string route_path, const fs::path& root,
                         StaticFileOptions options) {
    if (!route_path.ends_with("/*")) {
        throw std::invalid_argument("static files: route path must end with \"/*\": " + route_path);
    }
    auto handler = static_files_route(root, std::move(options), &routes);
    routes.register_route({.path = std::move(route_path), .handler = std::move(handler)});
}

std::optional<StaticDirConfig> static_dir_config_from_env() {
    const char* dir = std::getenv("MCP_STATIC_DIR");
    if (!dir || !*dir) return std::nullopt;
    const char* prefix_env = std::getenv("MCP_STATIC_PREFIX");
    std::string prefix = prefix_env && *prefix_env ? prefix_env : "/";
    if (prefix.front() != '/' || prefix.find('*') != std::string::npos || prefix.find('?') != std::string::npos) {
        throw std::invalid_argument("MCP_STATIC_PREFIX must be a path such as / or /assets: " + prefix);
    }
    while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
    const std::string route_path = prefix == "/" ? "/*" : prefix + "/*";
    return StaticDirConfig{fs::path(dir), route_path};  // native encoding, like other file settings
}

} // namespace asio_full_mcp

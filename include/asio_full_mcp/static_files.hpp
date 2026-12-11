// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "common.hpp"
#include "http_response.hpp"
#include "http_routes.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// ============================================================================
// Static files from a folder on disk
//
// Serves the files below a folder (HTML, CSS, scripts, images) through a
// prefix route, e.g. everything below "/assets/" from "/srv/www":
//
//   asio_full_mcp::register_static_dir(state.http_routes, "/assets/*", "/srv/www");
//
// or the whole site as a catch-all ("/*"). Without a plugin, the server mounts
// MCP_STATIC_DIR at MCP_STATIC_PREFIX (default "/") by itself (run_server()).
// The usual route rules apply: exact routes and longer prefixes win, so /mcp,
// the OAuth endpoints and /.well-known/... are never shadowed by a folder.
//
// Safety: the request path is percent-decoded once; NUL and control
// characters, "\", ":" (drive letters, alternate data streams), an absolute
// path and any segment starting with "." ("..", ".git", ".env") are refused
// with 404. The resolved path (std::filesystem::weakly_canonical, which also
// follows symlinks) must lie below the canonical folder, so a symlink that
// points outside the folder is refused too. Only regular files are served;
// a directory serves its index.html, never a listing. GET and HEAD only
// (405 + Allow otherwise). No Range requests (no Accept-Ranges).
//
// Each response has Content-Type (by file extension, static_content_type()),
// X-Content-Type-Options: nosniff, Cache-Control (StaticFileOptions), a weak
// ETag made of the file's size and modification time and Last-Modified;
// If-None-Match (or, without it, an If-Modified-Since equal to Last-Modified)
// answers 304. Files are read synchronously on the I/O thread, so they are
// capped (max_file_bytes; bigger files get 404 and a log line). Small files
// are kept in an in-memory cache keyed by path, size and modification time:
// every request still checks the file's metadata, so a changed file is
// served fresh.
// ============================================================================

namespace asio_full_mcp {

struct StaticFileOptions {
    // Cache-Control of every file response. "no-cache" = browsers keep the
    // file but revalidate it each time (cheap 304 thanks to the ETag).
    std::string cache_control = "no-cache";
    // Bigger files are not served (404). Files are read in one piece on the
    // I/O thread; keep this small.
    std::uintmax_t max_file_bytes = 8u * 1024 * 1024;
    // Total bytes of file contents kept in memory; 0 turns the cache off.
    std::uintmax_t cache_bytes = 8u * 1024 * 1024;
    // Files bigger than this are read from disk on every request.
    std::uintmax_t cache_max_file_bytes = 1024 * 1024;
};

// Options from MCP_STATIC_MAX_AGE (seconds; set = "public, max-age=N"
// instead of "no-cache"), MCP_STATIC_MAX_FILE_BYTES and MCP_STATIC_CACHE_BYTES
// (0 = no cache); defaults as in StaticFileOptions.
StaticFileOptions static_file_options_from_env();

// The Content-Type for a file name or path, by its extension (lower or upper
// case); "application/octet-stream" for unknown ones.
std::string_view static_content_type(std::string_view file_name);

// The raw subpath of a request ("css/site.css", "a%20b.txt") as a relative
// path, or nullopt if it must not be served (see the safety rules above).
// An empty subpath gives an empty path (the folder itself).
std::optional<std::filesystem::path> static_relative_path(std::string_view raw_subpath);

// A route handler serving the files below `root` (which must exist and be a
// directory: std::invalid_argument otherwise). A file that does not exist
// gets the standard 404 listing the endpoints of `routes_for_404` if given,
// else a plain 404. Thread-safe (the cache has its own lock).
HttpRouteHandler static_files_route(const std::filesystem::path& root, StaticFileOptions options = {},
                                    const HttpRouteRegistry* routes_for_404 = nullptr);

// Registers static_files_route(root, options, &routes) at `route_path`, a
// prefix route ("/assets/*" or "/*"); std::invalid_argument for other paths
// or a missing folder. Several folders can be mounted at different prefixes.
void register_static_dir(HttpRouteRegistry& routes, std::string route_path, const std::filesystem::path& root,
                         StaticFileOptions options = {});

// MCP_STATIC_DIR and MCP_STATIC_PREFIX ("/" or "/assets") as the route path
// for register_static_dir() ("/*", "/assets/*"), or nullopt when
// MCP_STATIC_DIR is unset. std::invalid_argument for a bad prefix.
struct StaticDirConfig {
    std::filesystem::path dir;
    std::string route_path;
};
std::optional<StaticDirConfig> static_dir_config_from_env();

} // namespace asio_full_mcp

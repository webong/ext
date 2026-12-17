// Bringing a pinned C library in: downloading the archive its citation names,
// checking its SHA-256 before using a byte of it, and either laying out a Go
// package for a project (ext bundle fetch) or placing the shared library in the
// user cache (the engine ext runs on).
#pragma once

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "citation.hpp"
#include "download.hpp"
#include "targz.hpp"

namespace ext {

struct FetchError : std::runtime_error {
  using std::runtime_error::runtime_error;
  // An archive that is not cached while offline.
  bool offline = false;
};

struct FetchLimits {
  std::uint64_t archive_bytes = 256ull << 20;
  std::uint64_t file_bytes = 256ull << 20;
  std::size_t files = 10000;
};

// Downloads url and returns its bytes. The default is an https GET (download.hpp).
using Fetcher = std::function<std::string(const std::string& url, std::uint64_t max_bytes)>;

struct FetchOptions {
  Citation citation;
  std::vector<std::string> drivers, targets;
  std::string dir;      // the package directory to write
  std::string package;  // default: the library name without "ext_"
  Fetcher fetch;        // empty: https
  std::string cache;    // verified archives; empty: <user cache>/ext-go/archives
  bool offline = false;
  FetchLimits limits;
  DownloadOptions downloads;  // for the default fetcher
};

// Lays the library out in options.dir for every target and driver, replacing what fetch
// wrote there before. Nothing is written until every archive has been downloaded and verified.
void fetch_library(const FetchOptions& options);

struct SharedOptions {
  Citation citation;
  std::string target;  // "goos/goarch"; default this program's
  std::string dir;     // extracted libraries; empty: <user cache>/ext-go/library
  Fetcher fetch;
  std::string cache;
  bool offline = false;
  FetchLimits limits;
  DownloadOptions downloads;
};

// The path of the purego shared library the citation publishes for the target, verified against
// the citation: a copy kept earlier when it still matches its digest, else the cached or
// downloaded archive, extracted by renaming complete files into place.
std::string shared_library(const SharedOptions& options);

// An https GET of url, at most max_bytes, as the default fetcher does it. Throws on failure.
std::string fetch_https(const std::string& url, std::uint64_t max_bytes, const DownloadOptions& downloads = {});

// The per-user cache directory: ~/Library/Caches, $XDG_CACHE_HOME or
// ~/.cache, %LocalAppData%. Throws when it cannot be told.
std::string user_cache_dir();

}  // namespace ext

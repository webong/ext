// Reading a .tar.gz (the archives a library release publishes) into memory:
// gzip with its checksum, then ustar/pax/GNU tar entries. Only regular files are
// returned; directories and symbolic links are skipped and anything else is refused.
#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>

namespace ext {

struct TarGzError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct TarLimits {
  std::uint64_t file_bytes = 256ull << 20;  // one extracted file
  std::size_t files = 10000;                // files extracted from one archive
};

// Inflates a gzip stream (every member), checking each member's CRC-32 and size.
// `limit` bounds the inflated size. Throws TarGzError.
std::string gunzip(const std::string& data, std::uint64_t limit);

// The regular files of a gzip-compressed tar, by name, with a leading "./" and
// trailing "/" removed. When root is not empty only the files under root/ are kept,
// named relative to it. A name that is not a portable relative path is refused.
// Throws TarGzError with the failing check named.
std::map<std::string, std::string> read_targz(const std::string& data, const std::string& root,
                                              const TarLimits& limits = {});

// True for a relative, slash-separated path that stays inside its root .
bool local_path(const std::string& p);

}  // namespace ext

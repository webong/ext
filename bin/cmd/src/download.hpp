// Fetching an archive or an index over HTTPS. Only https URLs with a host and
// without credentials or a fragment are fetched, at most five redirects are
// followed (to https only), and the body never exceeds the limit whatever the
// server says. The bytes are not verified here: check them against a pinned
// digest, as the engine does when it installs an archive.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace ext {

inline constexpr std::uint64_t kMaxArchiveBytes = 512ull << 20;
inline constexpr int kMaxDownloadRedirects = 5;

struct DownloadError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct DownloadOptions {
  // PEM bundle of the roots to trust instead of the system's. For tests that
  // serve from a local origin; no environment variable selects it.
  std::string ca_file;
  int timeout_seconds = 300;
};

// True when this build can download (it was built with libcurl).
bool downloads_available();

// Downloads url into destination, which must not exist, and leaves no file
// behind on failure. Throws DownloadError.
void download(const std::string& url, const std::string& destination, std::uint64_t max_bytes = kMaxArchiveBytes,
              const DownloadOptions& options = {});

}  // namespace ext

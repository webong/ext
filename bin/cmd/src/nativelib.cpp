#include "nativelib.hpp"

#include <cstdlib>
#include <iostream>
#include <mutex>

#include "citation.hpp"
#include "fetchlib.hpp"
#include "home.hpp"

namespace ext {

namespace {

struct Result {
  std::optional<std::string> path;
  std::string why;
};

std::mutex mutex;
std::map<std::string, Result>& resolved() {
  static std::map<std::string, Result> m;
  return m;
}

std::string env_or_empty(const char* name) {
  const char* v = std::getenv(name);
  return v ? v : "";
}

Result resolve(const NativeLib& lib, const DownloadOptions& downloads) {
  if (std::string path = env_or_empty(lib.env); !path.empty()) return {path, ""};
  const std::string file = native_library_file(lib, platform_os());
  std::string looked;
  auto look = [&](const std::string& path) {
    looked += (looked.empty() ? "" : " or ") + path;
  };
  if (std::string(lib.name) == kLedgerLib.name) {
    if (std::string plugin = env_or_empty(kPluginLib.env); !plugin.empty()) {
      const std::string beside = join_path(dir_name(plugin), file);
      if (is_regular_file(beside)) return {beside, ""};
      look(beside);
    }
  }
  if (const std::string dir = executable_dir(); !dir.empty()) {
    const std::string bundled = join_path(join_path(dir, "ext-lib"), file);
    if (is_regular_file(bundled)) return {bundled, ""};
    look(bundled);
  }
  const auto& cited = embedded_citations();
  const auto it = cited.find(lib.name);
  if (it == cited.end()) {
    return {std::nullopt, std::string("set ") + lib.env + " to its shared library or install it in " + looked +
                              "; this ext build pins no release to download"};
  }
  Citation citation;
  try {
    citation = parse_citation(it->second);
    if (citation.library != lib.name) throw CitationError(std::string("embedded citation cites ") + citation.library);
  } catch (const std::exception& e) {
    return {std::nullopt, std::string("embedded ") + lib.name + ".citation.json: " + e.what()};
  }
  const std::string target = std::string(platform_os()) + "/" + platform_arch();
  SharedOptions options;
  options.citation = citation;
  options.target = target;
  options.offline = !env_or_empty("EXT_OFFLINE").empty();
  options.downloads = downloads;
  options.downloads.timeout_seconds = 600;
  const DownloadOptions transfer = options.downloads;
  options.fetch = [&lib, &citation, target, transfer](const std::string& url, std::uint64_t max) {
    std::cerr << "ext: downloading " << lib.name << " " << citation.version << " for " << target << " from " << url << '\n';
    return fetch_https(url, max, transfer);
  };
  try {
    return {shared_library(options), ""};
  } catch (const FetchError& e) {
    if (e.offline) {
      return {std::nullopt, std::string("EXT_OFFLINE is set and ") + lib.name + " " + citation.version +
                                " is not in the cache; unset it, set " + lib.env + ", or install it in " + looked};
    }
    return {std::nullopt, e.what()};
  } catch (const std::exception& e) {
    return {std::nullopt, e.what()};
  }
}

}  // namespace

std::string native_library_file(const NativeLib& lib, const std::string& os) {
  if (os == "darwin") return std::string("lib") + lib.base + ".dylib";
  if (os == "windows") return std::string(lib.base) + ".dll";
  return std::string("lib") + lib.base + ".so";
}

std::optional<std::string> resolve_native_library(const NativeLib& lib, std::string* why, const DownloadOptions& downloads) {
  std::lock_guard<std::mutex> lock(mutex);
  auto it = resolved().find(lib.name);
  if (it == resolved().end()) it = resolved().emplace(lib.name, resolve(lib, downloads)).first;
  if (why) *why = it->second.why;
  return it->second.path;
}

void reset_native_libraries() {
  std::lock_guard<std::mutex> lock(mutex);
  resolved().clear();
}

}  // namespace ext

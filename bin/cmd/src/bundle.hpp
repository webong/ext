// "ext bundle plan|inspect|install <bundle.json>": a bundle composes existing
// pinned package archives. Resolution, package verification and publication are
// the engine's; this reads the bundle, fetches and stages the archives, checks
// each against its pinned manifest, then publishes them in dependency order with
// a journal so an interrupted install can be rerun.
//
// Not here: "ext bundle fetch|bind" and bundle "native" jobs, which generate Go
// source or install Go-specific artifacts and stay with the Go ext.
#pragma once

#include <string>

#include "command.hpp"
#include "download.hpp"
#include "json.hpp"

namespace ext {

class BundleManager {
 public:
  explicit BundleManager(std::string home, DownloadOptions downloads = {})
      : home_(std::move(home)), downloads_(std::move(downloads)) {}
  // args are the arguments after "bundle".
  int run(const Args& args, Streams& io);

 private:
  void run_one(const std::string& op, const std::string& file, Streams& io);
  void publish(const Json& order, const std::string& digest, const std::function<void(const std::string&)>& install,
               Streams& io);
  void save_journal(const Json& journal) const;

  std::string home_;
  DownloadOptions downloads_;
};

// Where an archive named by a bundle is: an https URL as written, or a path under the
// bundle's own directory. Throws std::runtime_error.
std::string bundle_archive_path(const std::string& bundle_file, const std::string& source);

}  // namespace ext

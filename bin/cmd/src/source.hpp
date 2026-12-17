// "ext source": named, pinned package catalogs. A source is a reviewed snapshot of
// an index (a JSON file or an https URL) kept in sources.json in the ext home;
// "ext package install --source <name>" selects from the snapshot, never from the
// network, and never trusts. Catalog semantics are the engine's; this owns the
// downloading and the local settings.
#pragma once

#include <string>

#include "command.hpp"
#include "download.hpp"
#include "json.hpp"

namespace ext {

// The archive a source selected for this platform.
struct SourceArchive {
  std::string location;  // a local path or an https URL
  std::string sha256;
  std::string id;  // the package the archive must hold
};

class SourceManager {
 public:
  explicit SourceManager(std::string home, DownloadOptions downloads = {})
      : home_(std::move(home)), downloads_(std::move(downloads)) {}

  int run(const Args& args, Streams& io);
  // Selects from the reviewed snapshot of a source; throws std::runtime_error.
  SourceArchive resolve(const std::string& name) const;

 private:
  Json load() const;
  void save(const Json& doc) const;
  std::string fetch(const std::string& where) const;
  Json snapshot(const std::string& where) const;
  void import_catalog(const std::string& dir, Streams& io);

  std::string home_;
  DownloadOptions downloads_;
};

// Where an index's archive is, given where the index is: an https archive stays on
// the index's origin and under its directory; a local one stays under the index's
// directory. Throws std::runtime_error.
std::string archive_location(const std::string& source, const std::string& archive);

}  // namespace ext

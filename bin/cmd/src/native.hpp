// The native jobs of a bundle: pinned C library builds laid out for a Go project as part of
// installing a bundle. Planning is pure; preparing downloads and verifies into the stage, and
// publishing replaces the destination under a receipt so an interrupted install resumes without
// ever overwriting what a user changed.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "citation.hpp"
#include "download.hpp"
#include "json.hpp"

namespace ext {

struct NativePlan {
  std::string library, version, dir, package;
  std::vector<Selection> selections;
  Json to_json() const;
};

// Validates the jobs of a bundle (data is the bundle document) without any IO. Throws
// std::runtime_error with the reason.
std::vector<NativePlan> plan_native(const Json& data, const std::string& target);

// A job whose output is staged and verified, ready to publish.
class PreparedNative {
 public:
  std::string id, root, relative, stage, digest;

  // True when the destination already holds exactly the staged output.
  bool current_matches() const;
  // Replaces the destination with the staged output, recording the intent first.
  void publish() const;

 private:
  struct State;
  State inspect() const;
  std::string directory_digest(const std::string& path) const;
  std::string destination() const;
  std::string state_paths(std::string* backup) const;
};

// <home>/artifacts/native/<target>, created (0700). Refuses a symlink in any component.
std::string native_artifact_root(const std::string& home, const std::string& target);

// Downloads and verifies every job into the stage; nothing is published yet.
std::vector<PreparedNative> prepare_native(const std::string& home, const Json& data, const std::vector<NativePlan>& plans,
                                           const std::string& root, const std::string& stage, const DownloadOptions& downloads);

}  // namespace ext

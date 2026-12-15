// A library citation (ext.library.citation/v1): one pinned release of a C library,
// where each platform's build is published and the SHA-256 it must have. Plain data
// that knows no library by name.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "json.hpp"

namespace ext {

inline constexpr const char* kCitationSchema = "ext.library.citation/v1";
inline constexpr const char* kDriverCGo = "cgo";
inline constexpr const char* kDriverC2Go = "c2go";
inline constexpr const char* kDriverPureGo = "purego";

struct CitationError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct CGoFiles {
  std::string include, static_;
  std::vector<std::string> cflags, ldflags;
};
struct PureGoFiles {
  std::string shared;
};
struct C2GoFiles {
  std::string go;
};

struct Asset {
  std::vector<std::string> targets;
  std::string url, sha256, root;
  std::optional<CGoFiles> cgo;
  std::optional<PureGoFiles> purego;
  std::optional<C2GoFiles> c2go;

  std::vector<std::string> driver_names() const;
  // The asset as its document, in the order a citation lists its members.
  Json to_json() const;
};

struct Citation {
  std::string schema, library, version;
  std::vector<Asset> assets;

  // The asset that serves driver for target ("goos/goarch"). Throws CitationError.
  const Asset& asset(const std::string& target, const std::string& driver) const;
  void validate() const;
};

// Decodes and validates a citation, refusing unknown fields and trailing documents.
Citation parse_citation(const std::string& text);
Citation read_citation(const std::string& file);

// The exact pinned asset used for one target and driver.
struct Selection {
  std::string target, driver;
  Asset asset;
  Json to_json() const;
};

// Resolves every requested target/driver pair without any IO; order follows targets, then drivers.
std::vector<Selection> plan_selections(const Citation& citation, const std::vector<std::string>& drivers,
                                       const std::vector<std::string>& targets);

}  // namespace ext

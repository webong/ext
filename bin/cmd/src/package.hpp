// Installed packages: the store under the ext home, the trust ledger beside it and
// the commands a package declares. The engine verifies, hashes and records; this
// layer chooses what ext does with the answers.
#pragma once

#include <string>
#include <vector>

#include "engine.hpp"
#include "json.hpp"

namespace ext {

inline constexpr const char* kCommandScope = "ext.command/v1";
inline constexpr const char* kTrustFile = ".package-trust.json";
inline constexpr const char* kGrantsFile = ".package-grants.json";

// One installed package: its manifest as the engine reports it.
struct Installed {
  Json manifest;
  std::string directory;

  std::string name() const { return manifest["identity"]["id"].str(); }
  std::string version() const { return manifest["identity"]["version"].str(); }
  std::string revision() const { return manifest["identity"]["revision"].str(); }
  bool supports(const std::string& contract, const std::string& version) const;
  // True when any contract in the manifest declares operation with "privilege": "elevated".
  bool declares_elevated(const std::string& operation) const;
  // "name/version, ..." of the contracts it serves.
  std::string contract_names() const;
  // The manifest declares requirements on other packages.
  bool has_requirements() const;
};

// A package the store could not read or verify.
struct Problem {
  std::string id;
  std::string status;  // the engine's name for the failure
};

struct Listing {
  std::vector<Installed> packages;
  std::vector<Problem> problems;
};

// The package store at a root, in ext's layout (ext.json, with plugin.json as the
// historical fallback). Opening it creates nothing.
class PackageStore {
 public:
  explicit PackageStore(std::string root);
  const std::string& root() const { return root_; }
  // The parent of the store: the ext home.
  std::string home() const;
  static Json layout();
  Object open() const;

  // Manifests read and checked against their directory names; artifacts are not
  // hashed, so the result is unverified. A package that cannot be read does not hide the others.
  Listing list_unverified() const;
  // Every package, read and verified; throws EngineError at the first that is not.
  std::vector<Installed> list() const;
  // One package, read and verified.
  Installed load(const std::string& id) const;
  // The directory digest the trust ledger records.
  std::string digest(const std::string& id) const;
  Installed install(const std::string& dir, bool upgrade) const;
  // id, when not empty, is the package the archive must hold.
  Installed install_archive(const std::string& archive, const std::string& sha256, const std::string& id = "") const;
  void remove(const std::string& id) const;

 private:
  std::string directory_of(const std::string& id) const;
  Installed from_row(const Json& row) const;
  std::string root_;
};

enum class TrustState { Untrusted, Trusted, Changed };

// This host's approval of reviewed package digests, kept per scope in
// packages/.package-trust.json. Approving a package here grants nothing to
// consumers in other scopes.
class Trust {
 public:
  explicit Trust(const std::string& home);
  const std::string& path() const { return path_; }
  // Digest by package id in the command scope, as of this load.
  const std::string* recorded(const std::string& id) const;
  TrustState state_in(const PackageStore& store, const Installed& p, const std::string& scope) const;
  bool trusted(const PackageStore& store, const Installed& p) const;
  bool trusted_in(const PackageStore& store, const Installed& p, const std::string& scope) const;
  void trust(const PackageStore& store, const Installed& p);
  void revoke(const std::string& id);
  // The scope that reports a package's status: the contract for a package that serves
  // exactly one, else the command scope.
  static std::string package_scope(const Installed& p);

 private:
  void reload();
  std::string path_;
  std::vector<std::pair<std::string, std::string>> by_id_;  // id, digest
};

enum class GrantState { Absent, Granted, Changed };

// Elevation grants per (package digest, operation), kept beside trust in
// packages/.package-grants.json. A grant lets ext ask the OS to elevate an
// operation; it never substitutes for package trust or OS authentication.
class Grants {
 public:
  explicit Grants(const std::string& home);
  const std::string& path() const { return path_; }
  GrantState state(const PackageStore& store, const std::string& id, const std::string& operation) const;
  bool granted(const PackageStore& store, const std::string& id, const std::string& operation) const;
  void grant(const PackageStore& store, const std::string& id, const std::string& operation) const;
  // Revokes one (id, operation) grant, or every grant for id when operation is empty.
  void revoke(const std::string& id, const std::string& operation = "") const;
  // Returns the JSON array of {"id","operation","digest"} objects (filtered by id when non-empty).
  Json list(const std::string& id = "") const;

 private:
  std::string path_;
};

// One command a package declares in the metadata key "ext.command/v1".
struct Declared {
  std::string name;
  std::string summary;
  std::string transport;  // "socket" for a guest that needs its own stdin, stdout and stderr
  std::vector<std::string> fd_flags;
};

struct DeclareError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// The commands a package declares. A package that does not declare the metadata
// key, or does not serve the ext.command contract, declares none. Throws
// DeclareError for an invalid declaration.
std::vector<Declared> declare(const Installed& p);
std::string declared_names(const std::vector<Declared>& d);

}  // namespace ext

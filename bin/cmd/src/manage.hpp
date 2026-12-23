// "ext package ...": install, upgrade, trust, list and remove packages whether or
// not they provide commands. Installing never trusts; the user trusts the
// installed content explicitly.
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

class Manager {
 public:
  Manager(PackageStore store, Trust trust) : store_(std::move(store)), trust_(std::move(trust)) {}
  // args are the arguments after "package".
  int run(const Args& args, Streams& io);

 private:
  int list(Streams& io);
  int plan(const Args& args, Streams& io);
  void install(bool upgrade, const std::string& dir, Streams& io);
  // Previews what the archive would replace, then installs it. from_source names the
  // source it was selected from, for the report; id is the package it must hold.
  // Imports a local package whose manifest is not at the managed path.
  void install_with_manifest(bool upgrade, const std::string& dir, const std::string& manifest_path, Streams& io);
  void install_archive(const std::string& archive, const std::string& sha256, const std::string& id,
                       const std::string& from_source, Streams& io);
  void trust_package(const std::string& id, Streams& io);
  void grant_package(const std::string& id, const std::string& operation, Streams& io);
  void revoke_package(const std::string& id, const std::string& operation, Streams& io);
  void inspect_grants(const std::string& id, Streams& io);
  void remove(const std::string& id, bool force, Streams& io);

  PackageStore store_;
  Trust trust_;
};

extern const char* const kManageUsage;

}  // namespace ext

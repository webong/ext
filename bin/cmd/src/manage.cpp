#include "platform.hpp"
#include "manage.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <cstring>
#include <ostream>

#include "author.hpp"
#include "govern.hpp"
#include "graph.hpp"
#include "index.hpp"
#include "inventory.hpp"
#include "resolve.hpp"
#include "serve.hpp"
#include "download.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "launcher.hpp"
#include "lock.hpp"
#include "plan.hpp"
#include "source.hpp"
#include "zip.hpp"
#include "text.hpp"

namespace ext {

const char* const kManageUsage =
    "usage: ext package <install|upgrade> <dir-or-archive> [--sha256 digest] | trust <id> | untrust <id> | grant <id> "
    "<operation> | revoke <id> [<operation>] | remove <id> [--force] | list | inspect <id> [--grants] | verify <id>\n"
    "       ext package install|upgrade <directory> --manifest <package-relative-path>\n"
    "       ext package plan [--without <id> | --with <sealed-package-dir>]\n"
    "       ext package install|upgrade --source <name>\n"
    "       ext package pack --descriptor <json> --protocol <contract/version> --binary <file> --output <directory> "
    "[--os target --arch target]\n"
    "       ext package pack <directory> --output <zip> [--os target --arch target]\n"
    "       ext package build <directory> --output <zip> [--os target --arch target] -- <command> [args...]\n"
    "       ext package seal <directory> [--os target --arch target] [--version version] [--manifest path]\n"
    "       ext package test <directory> [--os target --arch target]\n"
    "       ext package doctor <installed-id>\n"
    "       ext package graph migrate --store <path> [--backend=file]\n"
    "       ext package serve <installed-package-id> <contract>@<version>\n"
    "       ext package inventory [scan] [--installer NAME] [--scope ID] [--json]\n"
    "       ext package claims [scan] [--adapter NAME] [--json]\n"
    "       ext package resolve [REQUIREMENT...] [--file PATH] [--pin ID] [--require-pin] [--prefer-installer NAME]... [--json | --exec -- COMMAND...]\n"
    "       ext package govern <bind|unbind|bindings|rule|rules|drift|audit> [OPTIONS]\n"
    "       ext package index <output> <archive>...";

namespace {

bool is_flag(const std::string& s) { return s.rfind("--", 0) == 0; }

}  // namespace

int Manager::run(const Args& args, Streams& io) {
  if (args.empty()) {
    io.err << kManageUsage << '\n';
    return 2;
  }
  const std::string sub = args[0];
  const Args rest(args.begin() + 1, args.end());
  std::optional<PackageWriterLock> lock;
  if (sub == "install" || sub == "upgrade" || sub == "trust" || sub == "untrust" || sub == "grant" ||
      sub == "revoke" || sub == "remove" || sub == "add" || sub == "refresh") {
    try {
      lock.emplace(store_.home());
    } catch (const std::exception& e) {
      io.err << "ext: " << e.what() << '\n';
      return 1;
    }
  }
  if (sub == "plan") return plan(rest, io);
  if (sub == "available" || sub == "add" || sub == "refresh") {
    io.err << "ext: legacy catalog activation has moved: use ext source import-catalog <directory>, ext source list, "
              "then ext package install --source <name> and explicit ext package trust <id>; source refresh never "
              "installs or trusts\n";
    return 2;
  }
  if (sub == "build" || sub == "pack" || sub == "seal" || sub == "test" || sub == "doctor") {
    return Author(store_, trust_).run(sub, rest, io);
  }
  if (sub == "index") return run_package_index(rest, io);
  if (sub == "graph") return run_package_graph(rest, io);
  if (sub == "inventory") return run_package_inventory(store_, trust_, rest, io);
  if (sub == "claims") return run_package_claims(store_, trust_, rest, io);
  if (sub == "resolve") return run_package_resolve(store_, rest, io);
  if (sub == "govern") return run_package_govern(store_, trust_, rest, io);
  if (sub == "serve") return run_package_serve(store_, trust_, rest, io);
  if (sub == "list" || sub == "ls") {
    if (!rest.empty()) {
      io.err << kManageUsage << '\n';
      return 2;
    }
    return list(io);
  }
  try {
    if ((sub == "install" || sub == "upgrade") && rest.size() == 3 && rest[1] == "--manifest") {
      try {
        install_with_manifest(sub == "upgrade", rest[0], rest[2], io);
      } catch (const std::exception& e) {
        io.err << "ext: package " << sub << ": " << e.what() << '\n';
        return 1;
      }
      return 0;
    }
    if ((sub == "install" || sub == "upgrade") && rest.size() == 2 && rest[0] == "--source") {
      try {
        SourceArchive archive = SourceManager(store_.home()).resolve(rest[1]);
        install_archive(archive.location, archive.sha256, archive.id, rest[1], io);
      } catch (const std::exception& e) {
        io.err << "ext: package source: " << e.what() << '\n';
        return 1;
      }
      return 0;
    }
    if ((sub == "install" || sub == "upgrade") && rest.size() == 3 && rest[1] == "--sha256") {
      install_archive(rest[0], rest[2], "", "", io);
      return 0;
    }
    if (sub == "grant") {
      if (rest.size() != 2 || is_flag(rest[0]) || is_flag(rest[1])) {
        io.err << kManageUsage << '\n';
        return 2;
      }
      grant_package(rest[0], rest[1], io);
      return 0;
    }
    if (sub == "revoke") {
      if ((rest.size() != 1 && rest.size() != 2) || is_flag(rest[0]) || (rest.size() == 2 && is_flag(rest[1]))) {
        io.err << kManageUsage << '\n';
        return 2;
      }
      revoke_package(rest[0], rest.size() == 2 ? rest[1] : "", io);
      return 0;
    }
    if (sub == "inspect" && rest.size() == 2 && !is_flag(rest[0]) && rest[1] == "--grants") {
      inspect_grants(rest[0], io);
      return 0;
    }
    bool force = false;
    Args operands = rest;
    if (sub == "remove" && operands.size() == 2 && operands[1] == "--force") {
      force = true;
      operands.pop_back();
    }
    if (operands.size() != 1 || is_flag(operands[0])) {
      io.err << kManageUsage << '\n';
      return 2;
    }
    const std::string& id = operands[0];
    try {
      if (sub == "install" || sub == "upgrade") {
        install(sub == "upgrade", id, io);
      } else if (sub == "inspect") {
        io.out << store_.load(id).manifest.dump() << '\n';
      } else if (sub == "verify") {
        Installed p = store_.load(id);
        io.out << "verified " << p.name() << " (trusted=" << (trust_.trusted(store_, p) ? "true" : "false") << ")\n";
      } else if (sub == "trust") {
        trust_package(id, io);
      } else if (sub == "untrust") {
        trust_.revoke(id);
        remove_launchers(store_.home(), id);
        io.out << id << " is no longer trusted\n";
      } else if (sub == "remove") {
        remove(id, force, io);
      } else {
        io.err << "ext: unknown package command \"" << sub << "\"\n" << kManageUsage << '\n';
        return 2;
      }
    } catch (const std::exception& e) {
      io.err << "ext: package " << sub << ' ' << id << ": " << e.what() << '\n';
      return 1;
    }
    return 0;
  } catch (const std::exception& e) {
    io.err << "ext: package " << sub << ": " << e.what() << '\n';
    return 1;
  }
}

void Manager::install(bool upgrade, const std::string& dir, Streams& io) {
  if (upgrade) check_replacement(store_, dir);
  Installed p = store_.install(dir, upgrade);
  std::string commands_note;
  std::vector<Declared> declared;
  std::string declaration_error;
  try {
    declared = declare(p);
  } catch (const DeclareError& e) {
    declaration_error = e.what();
  }
  io.out << "installed " << p.name() << ' ' << p.version() << " (not trusted)\n";
  if (!declaration_error.empty()) {
    io.out << "commands unavailable: " << declaration_error << '\n';
  } else if (!declared.empty()) {
    io.out << "commands: " << declared_names(declared) << '\n';
  }
  io.out << "capabilities: " << p.contract_names() << '\n';
  io.out << "to trust this package: ext package trust " << p.name() << '\n';
}

// Imports a local package under the managed store's layout. Only the private copy
// changes: the normal install path still seals or verifies the package, checks
// upgrades and leaves approval to the user.
void Manager::install_with_manifest(bool upgrade, const std::string& dir, const std::string& manifest_path,
                                    Streams& io) {
  if (manifest_path.empty()) throw std::runtime_error("--manifest requires a package-relative path");
  FileStat st = link_stat(dir);
  if (!st.exists) throw std::runtime_error(dir + ": " + std::strerror(errno));
  if (!st.is_dir) throw std::runtime_error("--manifest requires a local package directory");
  // The manifest is a regular file reached through plain directories only.
  auto located = [&](const std::string& root) {
    bool ok = safe_archive_path(manifest_path);
    std::string current = root;
    std::size_t start = 0;
    while (ok) {
      const std::size_t slash = manifest_path.find('/', start);
      const bool last = slash == std::string::npos;
      current = join_path(current, manifest_path.substr(start, last ? std::string::npos : slash - start));
      const FileStat part = link_stat(current);
      if (!part.exists) {
        throw std::runtime_error("manifest \"" + manifest_path + "\": " + std::strerror(errno));
      }
      ok = last ? part.is_file : part.is_dir;
      if (last) break;
      start = slash + 1;
    }
    if (!ok) throw std::runtime_error("manifest \"" + manifest_path + "\": invalid package manifest path");
  };
  located(dir);
  const std::string managed = PackageStore::layout()["manifest_path"].str();
  if (manifest_path == managed) return install(upgrade, dir, io);
  const std::string stage = make_temp_dir("ext-manifest-import-");
  struct Cleanup {
    std::string d;
    ~Cleanup() { remove_all(d); }
  } cleanup{stage};
  copy_tree(dir, stage);
  located(stage);
  const std::string target = join_path(stage, managed);
  if (link_stat(target).exists) {
    throw std::runtime_error("package already contains \"" + managed + "\", the managed manifest path");
  }
  if (errno != ENOENT) throw std::runtime_error(target + ": " + std::strerror(errno));
  if (rename(join_path(stage, manifest_path).c_str(), target.c_str()) != 0) {
    throw std::runtime_error(std::string("rename: ") + std::strerror(errno));
  }
  install(upgrade, stage, io);
}

void Manager::install_archive(const std::string& archive, const std::string& sha256, const std::string& id,
                              const std::string& from_source, Streams& io) {
  const std::string work = make_temp_dir("ext-package-preflight-");
  struct Cleanup {
    std::string d;
    ~Cleanup() { remove_all(d); }
  } cleanup{work};
  std::string path = archive;
  if (archive.rfind("https://", 0) == 0) {
    path = join_path(work, "archive");
    try {
      download(archive, path);
    } catch (const std::exception& e) {
      throw std::runtime_error(e.what());
    }
  } else if (archive.find("://") != std::string::npos) {
    throw std::runtime_error("a remote archive requires an HTTPS URL");
  }
  // Extract into a scratch store first so the user's replacement checks see the
  // package; publication checks the pin again, so a changed local file cannot
  // skip the preview. Downloaded bytes are reused.
  PackageStore scratch(join_path(work, "packages"));
  Installed preview = scratch.install_archive(path, sha256, id);
  check_replacement(store_, preview.directory);
  Installed p = store_.install_archive(path, sha256, id);
  io.out << "installed " << p.name();
  if (!from_source.empty()) io.out << " from source " << from_source;
  io.out << " (not trusted)\ncapabilities: " << p.contract_names()
         << "\nreview it, then run: ext package trust " << p.name() << '\n';
}

void Manager::trust_package(const std::string& id, Streams& io) {
  check_requirements(store_);
  Installed p = store_.load(id);
  // Read the declaration and check the launchers' targets before approving anything.
  declared_launchers(p);
  trust_.trust(store_, p);
  io.out << "trusted " << p.name() << ' ' << p.version() << '\n';
  const std::vector<std::string> launchers = install_launchers(store_.home(), p);
  if (!launchers.empty()) {
    io.out << "launchers installed in " << launcher_directory() << ':';
    for (const std::string& name : launchers) io.out << ' ' << name;
    io.out << '\n';
  }
}

void Manager::grant_package(const std::string& id, const std::string& operation, Streams& io) {
  Installed p = store_.load(id);
  if (!trust_.trusted(store_, p)) {
    throw std::runtime_error("package " + id + " must be trusted before granting elevated privilege");
  }
  if (!p.declares_elevated(operation)) {
    throw std::runtime_error("package " + id + " does not declare elevated privilege for operation \"" + operation + "\"");
  }
  Grants(store_.home()).grant(store_, id, operation);
  io.out << "granted elevated privilege for " << id << ' ' << operation << '\n';
}

void Manager::revoke_package(const std::string& id, const std::string& operation, Streams& io) {
  Grants(store_.home()).revoke(id, operation);
  if (operation.empty()) {
    io.out << "revoked elevated privilege grants for " << id << '\n';
  } else {
    io.out << "revoked elevated privilege for " << id << ' ' << operation << '\n';
  }
}

void Manager::inspect_grants(const std::string& id, Streams& io) {
  Installed p = store_.load(id);
  const std::string current = store_.digest(id);
  const Json records = Grants(store_.home()).list(id);
  Json out = Json::array();
  if (records.is_array()) {
    for (const Json& r : records.as_array()) {
      Json item = Json::object();
      const std::string digest = r["digest"].str();
      item.set("id", r["id"].str())
          .set("operation", r["operation"].str())
          .set("digest", digest)
          .set("state", digest == current ? "granted" : "changed");
      out.push(std::move(item));
    }
  }
  io.out << out.dump() << '\n';
}

void Manager::remove(const std::string& id, bool force, Streams& io) {
  if (!force) check_removal(store_, id);
  store_.remove(id);
  trust_.revoke(id);
  Grants(store_.home()).revoke(id);
  remove_launchers(store_.home(), id);
  io.out << "removed " << id << '\n';
}

int Manager::list(Streams& io) {
  Listing listing;
  try {
    listing = store_.list_unverified();
  } catch (const std::exception& e) {
    io.err << "ext: package list: " << e.what() << '\n';
    return 1;
  }
  std::vector<Row> rows{{"PACKAGE", "VERSION", "TRUST", "CAPABILITIES", "COMMANDS"}};
  for (const Installed& p : listing.packages) {
    std::string commands;
    try {
      commands = declared_names(declare(p));
    } catch (const DeclareError& e) {
      commands = std::string("invalid: ") + e.what();
    }
    std::string state = "untrusted";
    try {
      TrustState s = trust_.state_in(store_, p, Trust::package_scope(p));
      if (s == TrustState::Trusted) state = "trusted";
      else if (trust_.recorded(p.name())) state = "changed";
    } catch (const std::exception&) {
      state = "error";
    }
    rows.push_back({p.name(), p.version(), state, p.contract_names(), commands});
  }
  io.out << format_table(rows);
  io.out.flush();
  for (const Problem& pr : listing.problems) {
    io.err << "ext: package " << pr.id << " failed verification: " << pr.status << '\n';
  }
  return 0;
}

int Manager::plan(const Args& args, Streams& io) {
  std::string without, with;
  if (!args.empty()) {
    if (args.size() != 2 || (args[0] != "--without" && args[0] != "--with")) {
      io.err << "usage: ext package plan [--without <id> | --with <sealed-package-dir>]\n";
      return 2;
    }
    (args[0] == "--without" ? without : with) = args[1];
  }
  Json report;
  try {
    report = resolve_plan(store_, without, with);
  } catch (const std::exception& e) {
    io.err << "ext: package plan: " << e.what() << '\n';
    return 1;
  }
  io.out << report.dump() << '\n';
  return report["status"].str() == "ok" ? 0 : 1;
}

}  // namespace ext

#include "launcher.hpp"


#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <set>
#include <stdexcept>

#include "fsutil.hpp"
#include "home.hpp"
#include "json.hpp"
#include "platform.hpp"
#include "sha256.hpp"
#include "zip.hpp"

namespace ext {

namespace {

// A launcher may be the package's own program (a product's is): bound it like a package, not a script.
constexpr std::uint64_t kLauncherLimit = 512ull << 20;

struct Record {
  std::string path;  // the installed file
  std::string package;
  std::string sha256;
};

std::string ledger_path(const std::string& home) { return join_path(home, kLauncherLedger); }

std::vector<Record> load_ledger(const std::string& home) {
  std::optional<std::string> text = read_file(ledger_path(home));
  std::vector<Record> out;
  if (!text) return out;
  Json doc = Json::parse(*text);
  for (const Json& r : doc["launchers"].is_array() ? doc["launchers"].as_array() : Json::Array{}) {
    out.push_back({r["path"].str(), r["package"].str(), r["sha256"].str()});
  }
  return out;
}

void save_ledger(const std::string& home, const std::vector<Record>& records) {
  Json list = Json::array();
  for (const Record& r : records) {
    Json row = Json::object();
    row.set("path", r.path).set("package", r.package).set("sha256", r.sha256);
    list.push(row);
  }
  Json doc = Json::object();
  doc.set("launchers", list);
  make_dirs(home);
  write_atomic(ledger_path(home), doc.dump() + "\n");
}

std::string extension_of(const std::string& path) {
  const std::size_t slash = path.find_last_of('/');
  const std::size_t dot = path.find_last_of('.');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash) || dot + 1 == path.size()) return "";
  return path.substr(dot);
}

// A launcher keeps the artifact's extension on Windows, where one decides how it runs.
std::string installed_name(const std::string& name, const std::string& source) {
  return platform_os() == std::string("windows") ? name + extension_of(source) : name;
}

std::string artifact_path(const Installed& p, const std::string& name) {
  for (const Json& a : p.manifest["artifacts"].is_array() ? p.manifest["artifacts"].as_array() : Json::Array{}) {
    if (a["name"].str() != name) continue;
    if (a["kind"].str() == "tree") return "";
    return a["path"].str();
  }
  return "";
}

}  // namespace

std::string launcher_directory() {
  if (const char* v = std::getenv("EXT_BIN_DIR")) {
    if (*v) return v;
  }
  const std::string d = executable_dir();
  return d.empty() ? "." : d;
}

std::vector<Launcher> declared_launchers(const Installed& p) {
  const Json* raw = p.manifest["metadata"].find(kLauncherScope);
  if (!raw) return {};
  const std::string who = p.name() + ": " + kLauncherScope + ": ";
  static const std::regex name_pattern("^[a-z][a-z0-9_-]{0,63}$");
  const Json& list = (*raw)["launchers"];
  if (!list.is_null() && !list.is_array()) throw DeclareError(who + "\"launchers\" must be an array");
  std::vector<Launcher> out;
  std::set<std::string> seen;
  for (const Json& l : list.is_array() ? list.as_array() : Json::Array{}) {
    if (!l.is_object()) throw DeclareError(who + "a launcher must be an object");
    for (const auto& [key, value] : l.as_object()) {
      (void)value;
      if (key != "name" && key != "artifact" && key != "os") {
        throw DeclareError(who + "unknown field \"" + key + "\"");
      }
    }
    const std::string name = l["name"].str();
    const std::string os = l["os"].str();
    if (!std::regex_match(name, name_pattern)) throw DeclareError(who + "invalid launcher name \"" + name + "\"");
    if (!os.empty() && os != "darwin" && os != "linux" && os != "windows") {
      throw DeclareError(who + "invalid os \"" + os + "\"");
    }
    if (!seen.insert(name + "/" + os).second) throw DeclareError(who + "launcher \"" + name + "\" is declared twice");
    const std::string source = artifact_path(p, l["artifact"].str());
    if (source.empty() || !safe_archive_path(source)) {
      throw DeclareError(who + "launcher \"" + name + "\" names no file artifact of the package");
    }
    if (!os.empty() && os != platform_os()) continue;
    Launcher launcher;
    launcher.name = name;
    launcher.source = source;
    launcher.file = installed_name(name, source);
    out.push_back(std::move(launcher));
  }
  return out;
}

std::vector<std::string> install_launchers(const std::string& home, const Installed& p) {
  const std::vector<Launcher> launchers = declared_launchers(p);
  if (launchers.empty()) return {};
  const std::string directory = launcher_directory();
  std::vector<Record> ledger = load_ledger(home);

  struct Staged {
    Launcher launcher;
    std::string contents;
    std::string path;
    std::string sha256;
  };
  std::vector<Staged> staged;
  // Check every launcher before writing any, so a conflict leaves nothing half installed.
  for (const Launcher& l : launchers) {
    Staged s{l, read_bounded(join_path(p.directory, l.source), kLauncherLimit), join_path(directory, l.file), ""};
    s.sha256 = sha256_hex(s.contents);
    FileStat st = link_stat(s.path);
    if (st.exists) {
      // Replaceable when it is what this package installed, or already the same bytes.
      std::optional<std::string> current = st.is_file ? read_file(s.path) : std::nullopt;
      bool ours = false;
      for (const Record& r : ledger) {
        if (r.path == s.path && r.package == p.name() && current && sha256_hex(*current) == r.sha256) ours = true;
      }
      if (!ours && !(current && *current == s.contents)) {
        throw std::runtime_error(s.path + " exists and is not a launcher installed by " + p.name());
      }
    }
    staged.push_back(std::move(s));
  }
  if (!make_dirs(directory)) throw std::runtime_error(directory + ": " + std::strerror(errno));
  std::vector<std::string> names;
  for (const Staged& s : staged) {
    write_atomic(s.path, s.contents);
    set_mode(s.path, 0755);
    bool known = false;
    for (Record& r : ledger) {
      if (r.path == s.path) {
        r.package = p.name();
        r.sha256 = s.sha256;
        known = true;
      }
    }
    if (!known) ledger.push_back({s.path, p.name(), s.sha256});
    names.push_back(s.launcher.file);
  }
  save_ledger(home, ledger);
  return names;
}

std::vector<std::string> remove_launchers(const std::string& home, const std::string& id) {
  std::vector<Record> ledger = load_ledger(home);
  std::vector<Record> keep;
  std::vector<std::string> removed;
  for (const Record& r : ledger) {
    if (r.package != id) {
      keep.push_back(r);
      continue;
    }
    FileStat st = link_stat(r.path);
    if (!st.exists || !st.is_file) continue;
    std::optional<std::string> current = read_file(r.path);
    if (current && sha256_hex(*current) == r.sha256) {
      if (unlink(r.path.c_str()) != 0 && errno != ENOENT) {
        throw std::runtime_error(r.path + ": " + std::strerror(errno));
      }
      removed.push_back(dir_name(r.path) == r.path ? r.path : r.path.substr(dir_name(r.path).size() + 1));
    }
  }
  if (keep.size() != ledger.size()) save_ledger(home, keep);
  return removed;
}

}  // namespace ext

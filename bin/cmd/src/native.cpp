#include "native.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>

#include "engine.hpp"
#include "fetchlib.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "sha256.hpp"
#include "targz.hpp"
#include "zip.hpp"

namespace fs = std::filesystem;

namespace ext {

namespace {

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

const std::set<std::string>& go_keywords() {
  static const std::set<std::string> k = {"break",  "default",     "func",   "interface", "select", "case",   "defer", "go",
                                          "map",    "struct",      "chan",   "else",      "goto",   "package", "switch", "const",
                                          "fallthrough", "if",     "range",  "type",      "continue", "for",  "import", "return",
                                          "var"};
  return k;
}

void check_relative(const std::string& relative) {
  if (!local_path(relative) || !safe_archive_path(relative)) fail("native destination must be a portable artifact-relative path");
  std::size_t start = 0;
  while (start <= relative.size()) {
    std::size_t end = relative.find('/', start);
    if (end == std::string::npos) end = relative.size();
    if (end > start && relative[start] == '.') fail("native destination cannot use hidden artifact directories");
    start = end + 1;
  }
}

// Refuses symlinks and files in every existing component.
std::string native_destination(const std::string& root, const std::string& relative) {
  check_relative(relative);
  fs::path current = root;
  std::size_t start = 0;
  while (start <= relative.size()) {
    std::size_t end = relative.find('/', start);
    if (end == std::string::npos) end = relative.size();
    current /= relative.substr(start, end - start);
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(current, ec);
    if (!fs::exists(status)) {
      start = end + 1;
      continue;
    }
    if (!fs::is_directory(status) || fs::is_symlink(status)) {
      fail("native destination traverses a non-directory or symlink: " + current.string());
    }
    start = end + 1;
  }
  return current.string();
}

bool valid_digest(const std::string& value) {
  if (value.size() != 64) return false;
  return std::all_of(value.begin(), value.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

void save_receipt(const std::string& path, const Json& receipt) {
  if (!make_dirs(dir_name(path))) fail("cannot create " + dir_name(path));
  write_atomic(path, receipt.dump_go());
}

}  // namespace

Json NativePlan::to_json() const {
  Json out = Json::object();
  Json sel = Json::array();
  for (const Selection& s : selections) sel.push(s.to_json());
  out.set("library", library).set("version", version).set("dir", dir).set("package", package).set("selections", sel);
  return out;
}

std::vector<NativePlan> plan_native(const Json& data, const std::string& target) {
  std::vector<NativePlan> plans;
  const Json* native = data.find("native");
  if (!native || !native->is_array()) return plans;
  std::vector<std::string> dirs;
  std::set<std::string> libraries;
  static const std::regex package_name("^[a-z][a-z0-9_]*$");
  for (const Json& job : native->as_array()) {
    const std::string job_dir = job["dir"].str();
    check_relative(job_dir);
    Citation citation;
    try {
      citation = parse_citation(job["citation"].dump_go());
    } catch (const std::exception& e) {
      fail(e.what());
    }
    if (!libraries.insert(citation.library).second) fail("duplicate native library " + citation.library);
    std::string dir = job_dir;
    for (char& c : dir) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const std::string& other : dirs) {
      if (dir == other || dir.rfind(other + "/", 0) == 0 || other.rfind(dir + "/", 0) == 0) {
        fail("overlapping native destinations: " + job_dir + " and " + other);
      }
    }
    dirs.push_back(dir);
    std::string name = job["package"].str();
    if (name.empty()) name = citation.library.rfind("ext_", 0) == 0 ? citation.library.substr(4) : citation.library;
    if (!std::regex_match(name, package_name) || go_keywords().count(name)) {
      fail("invalid generated Go package name " + Json(name).dump_go());
    }
    std::vector<std::string> drivers;
    if (const Json* d = job.find("drivers"); d && d->is_array()) {
      for (const Json& x : d->as_array()) drivers.push_back(x.str());
    }
    NativePlan plan;
    try {
      plan.selections = plan_selections(citation, drivers, {target});
    } catch (const std::exception& e) {
      fail(e.what());
    }
    plan.library = citation.library;
    plan.version = citation.version;
    plan.dir = job_dir;
    plan.package = name;
    plans.push_back(std::move(plan));
  }
  return plans;
}

std::string native_artifact_root(const std::string& home, const std::string& target) {
  std::error_code ec;
  fs::path root = fs::weakly_canonical(fs::absolute(home, ec), ec);
  if (ec) fail("cannot resolve " + home);
  const std::string relative = "artifacts/native/" + target;
  const std::string destination = native_destination(root.string(), relative);
  if (!make_dirs(destination)) fail("cannot create " + destination);
  return destination;
}

// ---- state: a receipt and a backup beside the destination, by digest of its relative path ----

struct PreparedNative::State {
  Json receipt;
  std::string receipt_path, backup, destination, have;
};

std::string PreparedNative::destination() const { return native_destination(root, relative); }

std::string PreparedNative::state_paths(std::string* backup) const {
  const fs::path dir = fs::path(root) / ".ext-bundle-state";
  std::error_code ec;
  const fs::file_status status = fs::symlink_status(dir, ec);
  if (fs::exists(status) && (!fs::is_directory(status) || fs::is_symlink(status))) fail("native state is not a real directory");
  const fs::path base = dir / sha256_hex(relative);
  *backup = base.string() + ".backup";
  return base.string() + ".json";
}

std::string PreparedNative::directory_digest(const std::string& path) const {
  std::error_code ec;
  const fs::file_status status = fs::symlink_status(path, ec);
  if (!fs::exists(status)) return "";
  if (!fs::is_directory(status) || fs::is_symlink(status)) fail("native output is not a real directory: " + path);
  Json in = Json::object();
  in.set("root", path);
  return library_call("directory_digest", in).as_string();
}

PreparedNative::State PreparedNative::inspect() const {
  State s;
  s.destination = destination();
  s.receipt_path = state_paths(&s.backup);
  s.receipt = Json::object();
  s.receipt.set("version", 1).set("id", id).set("dir", relative);
  std::error_code ec;
  if (fs::exists(fs::symlink_status(s.receipt_path, ec))) {
    const std::string text = read_bounded(s.receipt_path, 4096);
    Json r;
    try {
      r = Json::parse(text);
    } catch (const std::exception& e) {
      fail(e.what());
    }
    const std::string current = r["current"].str(), pending = r["pending"].str();
    if (!r["version"].is_int() || r["version"].as_int() != 1 || r["id"].str() != id || r["dir"].str() != relative ||
        (!current.empty() && !valid_digest(current)) || (!pending.empty() && !valid_digest(pending))) {
      fail("native receipt does not match destination");
    }
    s.receipt = Json::object();
    s.receipt.set("version", 1).set("id", id).set("dir", relative);
    if (!current.empty()) s.receipt.set("current", current);
    if (!pending.empty()) s.receipt.set("pending", pending);
  }
  const std::string current = s.receipt["current"].str(), pending = s.receipt["pending"].str();
  s.have = directory_digest(s.destination);
  const std::string old = directory_digest(s.backup);
  if (!pending.empty() && pending != digest) fail("native upgrade pending; rerun the original bundle before another replacement");
  if (!old.empty() && (pending.empty() || old != current || current.empty())) fail("native backup differs from receipt");
  if (!s.have.empty() && s.have != digest && (current.empty() || s.have != current)) {
    fail("native destination " + s.destination +
         " contains different content than its receipt; preserve user changes before replacing it");
  }
  if (!old.empty() && !s.have.empty() && s.have != digest) fail("native upgrade has conflicting old outputs");
  if (!pending.empty() && !current.empty() && s.have.empty() && old.empty()) fail("pending native upgrade lost its previous output");
  return s;
}

bool PreparedNative::current_matches() const { return inspect().have == digest; }

void PreparedNative::publish() const {
  State s = inspect();
  std::error_code ec;
  if (s.have != digest) {
    // Persist intent before moving any published bytes. Replaying this pending record checks both
    // the previous output and the newly prepared output.
    if (s.receipt["pending"].str().empty()) {
      Json r = Json::object();
      r.set("version", 1).set("id", id).set("dir", relative);
      if (!s.have.empty()) r.set("current", s.have);
      r.set("pending", digest);
      s.receipt = r;
      save_receipt(s.receipt_path, s.receipt);
    }
    if (!s.have.empty()) {
      fs::rename(s.destination, s.backup, ec);
      if (ec) fail("rename " + s.destination + " " + s.backup + ": " + go_errno(ec.value()));
    }
    fs::create_directories(fs::path(s.destination).parent_path(), ec);
    native_destination(root, relative);
    fs::rename(stage, s.destination, ec);
    if (ec) fail("rename " + stage + " " + s.destination + ": " + go_errno(ec.value()));
  }
  if (directory_digest(s.destination) != digest) fail("published native output failed digest verification");
  const std::string old = directory_digest(s.backup);
  if (!old.empty()) {
    if (old != s.receipt["current"].str()) fail("native backup changed during publication");
    fs::remove_all(s.backup, ec);
    if (ec) fail("remove " + s.backup + ": " + go_errno(ec.value()));
  }
  Json r = Json::object();
  r.set("version", 1).set("id", id).set("dir", relative).set("current", digest);
  save_receipt(s.receipt_path, r);
}

std::vector<PreparedNative> prepare_native(const std::string& home, const Json& data, const std::vector<NativePlan>& plans,
                                           const std::string& root, const std::string& stage, const DownloadOptions& downloads) {
  std::vector<PreparedNative> prepared;
  if (plans.empty()) return prepared;
  const Json::Array& jobs = data["native"].as_array();
  for (std::size_t i = 0; i < plans.size(); ++i) {
    const NativePlan& plan = plans[i];
    native_destination(root, plan.dir);
    FetchOptions o;
    o.citation = parse_citation(jobs[i]["citation"].dump_go());
    for (const Json& d : jobs[i]["drivers"].as_array()) o.drivers.push_back(d.str());
    o.targets = {data["target"].str()};
    o.dir = join_path(stage, "native-" + std::to_string(i));
    o.package = plan.package;
    o.cache = join_path(join_path(home, "cache"), "native");
    o.downloads = downloads;
    try {
      fetch_library(o);
    } catch (const std::exception& e) {
      fail("prepare native " + plan.library + ": " + e.what());
    }
    PreparedNative n;
    n.id = "native:" + plan.library;
    n.root = root;
    n.relative = plan.dir;
    n.stage = o.dir;
    Json in = Json::object();
    in.set("root", o.dir);
    n.digest = library_call("directory_digest", in).as_string();
    n.current_matches();
    prepared.push_back(std::move(n));
  }
  return prepared;
}

}  // namespace ext

#include "package.hpp"

#include <algorithm>
#include <regex>

#include "home.hpp"

namespace ext {

bool Installed::has_requirements() const {
  return manifest["requires"].is_array() && !manifest["requires"].as_array().empty();
}

bool Installed::supports(const std::string& contract, const std::string& ver) const {
  const Json& contracts = manifest["contracts"];
  if (!contracts.is_array()) return false;
  for (const Json& c : contracts.as_array()) {
    if (c["name"].str() == contract && c["version"].str() == ver) return true;
  }
  return false;
}

bool Installed::declares_elevated(const std::string& operation) const {
  const Json& contracts = manifest["contracts"];
  if (!contracts.is_array()) return false;
  for (const Json& c : contracts.as_array()) {
    const Json& ops = c["operations"];
    if (!ops.is_array()) continue;
    for (const Json& op : ops.as_array()) {
      if (op["name"].str() == operation && op["privilege"].str() == "elevated") return true;
    }
  }
  return false;
}

std::string Installed::contract_names() const {
  std::string out;
  const Json& contracts = manifest["contracts"];
  if (!contracts.is_array()) return out;
  for (const Json& c : contracts.as_array()) {
    if (!out.empty()) out += ", ";
    out += c["name"].str() + "/" + c["version"].str();
  }
  return out;
}

PackageStore::PackageStore(std::string root) : root_(std::move(root)) {}

std::string PackageStore::home() const { return dir_name(root_); }

Json PackageStore::layout() {
  Json l = Json::object();
  l.set("manifest_path", "ext.json").set("fallback_path", "plugin.json");
  return l;
}

Object PackageStore::open() const {
  Json config = Json::object();
  config.set("object", "store").set("root", root_).set("layout", layout());
  return Object::open(config);
}

Installed PackageStore::from_row(const Json& row) const {
  Installed p;
  p.manifest = row["manifest"];
  p.directory = row["directory"].str();
  if (p.directory.empty()) p.directory = join_path(root_, p.name());
  return p;
}

Listing PackageStore::list_unverified() const {
  Object store = open();
  Json listing = store.call("list_unverified");
  Listing out;
  for (const Json& row : listing["packages"].as_array()) out.packages.push_back(from_row(row));
  for (const Json& row : listing["problems"].as_array()) {
    out.problems.push_back({row["id"].str(), library_call("code_name", [&] {
                              Json in = Json::object();
                              in.set("code", row["status"]);
                              return in;
                            }()).str()});
  }
  return out;
}

std::vector<Installed> PackageStore::list() const {
  Object store = open();
  Json rows = store.call("list");
  std::vector<Installed> out;
  for (const Json& row : rows.as_array()) out.push_back(from_row(row));
  return out;
}

// The package's directory as the store names it (the store encodes ids; it is
// not simply root/id), found by asking it.
std::string PackageStore::directory_of(const std::string& id) const {
  for (const Installed& p : list_unverified().packages) {
    if (p.name() == id) return p.directory;
  }
  return join_path(root_, id);
}

Installed PackageStore::load(const std::string& id) const {
  Object store = open();
  Json in = Json::object();
  in.set("id", id);
  Installed p;
  p.manifest = store.call("load", in);
  p.directory = directory_of(id);
  return p;
}

std::string PackageStore::digest(const std::string& id) const {
  Json in = Json::object();
  in.set("root", root_).set("id", id).set("layout", layout());
  return library_call("store_digest", in).str();
}

Installed PackageStore::install(const std::string& dir, bool upgrade) const {
  Object store = open();
  Json in = Json::object();
  in.set("source", dir).set("preserve_executable", true);
  Json manifest = store.call(upgrade ? "upgrade" : "install", in);
  Installed p;
  p.manifest = manifest;
  p.directory = directory_of(p.name());
  return p;
}

Installed PackageStore::install_archive(const std::string& archive, const std::string& sha256, const std::string& id) const {
  Object store = open();
  Json in = Json::object();
  in.set("archive", archive).set("sha256", sha256).set("preserve_executable", true);
  if (!id.empty()) in.set("id", id);
  Json manifest = store.call("install_archive", in);
  Installed p;
  p.manifest = manifest;
  p.directory = directory_of(p.name());
  return p;
}

void PackageStore::remove(const std::string& id) const {
  Object store = open();
  Json in = Json::object();
  in.set("id", id);
  store.call("remove", in);
}

// ---- trust ----

Trust::Trust(const std::string& home) : path_(join_path(packages_root(home), kTrustFile)) { reload(); }

void Trust::reload() {
  by_id_.clear();
  std::optional<std::string> text = read_file(path_);
  if (!text) return;
  Json doc = Json::parse(*text);
  for (const Json& r : doc["records"].is_array() ? doc["records"].as_array() : Json::Array{}) {
    const std::string scope = r["scope"].str();
    if (scope != kCommandScope) continue;
    std::string id = r["id"].str();
    auto it = std::find_if(by_id_.begin(), by_id_.end(), [&](const auto& kv) { return kv.first == id; });
    if (it != by_id_.end()) it->second = r["digest"].str();
    else by_id_.emplace_back(id, r["digest"].str());
  }
}

const std::string* Trust::recorded(const std::string& id) const {
  for (const auto& kv : by_id_) {
    if (kv.first == id && !kv.second.empty()) return &kv.second;
  }
  return nullptr;
}

TrustState Trust::state_in(const PackageStore& store, const Installed& p, const std::string& scope) const {
  Json in = Json::object();
  in.set("path", path_).set("scope", scope).set("id", p.name()).set("digest", store.digest(p.name()));
  std::string s = library_call("trust_state", in).str();
  if (s == "trusted") return TrustState::Trusted;
  if (s == "changed") return TrustState::Changed;
  return TrustState::Untrusted;
}

bool Trust::trusted_in(const PackageStore& store, const Installed& p, const std::string& scope) const {
  return state_in(store, p, scope) == TrustState::Trusted;
}

bool Trust::trusted(const PackageStore& store, const Installed& p) const {
  return trusted_in(store, p, package_scope(p));
}

void Trust::trust(const PackageStore& store, const Installed& p) {
  const std::string digest = store.digest(p.name());
  auto record = [&](const std::string& scope) {
    Json in = Json::object();
    in.set("path", path_).set("scope", scope).set("id", p.name()).set("digest", digest);
    library_call("trust_record", in);
  };
  // The user approved this package's reviewed bytes. Record that approval for each
  // capability the manifest declares; consumers still choose policy and authorize
  // individual calls.
  record(kCommandScope);
  record(package_scope(p));
  for (const Json& c : p.manifest["contracts"].is_array() ? p.manifest["contracts"].as_array() : Json::Array{}) {
    record(c["name"].str() + "/" + c["version"].str());
  }
  reload();
}

void Trust::revoke(const std::string& id) {
  std::optional<std::string> text = read_file(path_);
  if (text) {
    Json doc = Json::parse(*text);
    for (const Json& r : doc["records"].is_array() ? doc["records"].as_array() : Json::Array{}) {
      if (r["id"].str() != id) continue;
      Json in = Json::object();
      in.set("path", path_).set("scope", r["scope"].str()).set("id", id);
      library_call("trust_revoke", in);
    }
  }
  reload();
}

std::string Trust::package_scope(const Installed& p) {
  const Json& contracts = p.manifest["contracts"];
  if (contracts.is_array()) {
    if (contracts.as_array().size() == 1) {
      const Json& c = contracts.as_array()[0];
      return c["name"].str() + "/" + c["version"].str();
    }
  }
  return kCommandScope;
}

// ---- elevation grants ----

Grants::Grants(const std::string& home) : path_(join_path(packages_root(home), kGrantsFile)) {}

GrantState Grants::state(const PackageStore& store, const std::string& id, const std::string& operation) const {
  Json in = Json::object();
  in.set("path", path_).set("id", id).set("operation", operation).set("digest", store.digest(id));
  std::string s = library_call("grant_state", in).str();
  if (s == "granted") return GrantState::Granted;
  if (s == "changed") return GrantState::Changed;
  return GrantState::Absent;
}

bool Grants::granted(const PackageStore& store, const std::string& id, const std::string& operation) const {
  return state(store, id, operation) == GrantState::Granted;
}

void Grants::grant(const PackageStore& store, const std::string& id, const std::string& operation) const {
  Json in = Json::object();
  in.set("path", path_).set("id", id).set("operation", operation).set("digest", store.digest(id));
  library_call("grant_record", in);
}

void Grants::revoke(const std::string& id, const std::string& operation) const {
  Json in = Json::object();
  in.set("path", path_).set("id", id);
  if (!operation.empty()) in.set("operation", operation);
  library_call("grant_revoke", in);
}

Json Grants::list(const std::string& id) const {
  Json in = Json::object();
  in.set("path", path_);
  if (!id.empty()) in.set("id", id);
  return library_call("grant_list", in);
}

// ---- declarations ----

std::vector<Declared> declare(const Installed& p) {
  const Json* raw = p.manifest["metadata"].find(kCommandScope);
  if (!raw || !p.supports("ext.command", "v1")) return {};
  const std::string who = p.name() + ": " + kCommandScope + ": ";
  static const std::regex name_pattern("^[a-z][a-z0-9_-]{0,63}$");
  std::vector<Declared> out;
  const Json& commands = (*raw)["commands"];
  if (!commands.is_null() && !commands.is_array()) throw DeclareError(who + "\"commands\" must be an array");
  for (const Json& c : commands.is_array() ? commands.as_array() : Json::Array{}) {
    Declared d;
    if (!c.is_object()) throw DeclareError(who + "a command must be an object");
    for (const auto& [key, value] : c.as_object()) {
      (void)value;
      if (key != "name" && key != "summary" && key != "transport" && key != "fdFlags") {
        throw DeclareError(who + "unknown field \"" + key + "\"");
      }
    }
    d.name = c["name"].str();
    d.summary = c["summary"].str();
    d.transport = c["transport"].str();
    if (c["fdFlags"].is_array()) {
      for (const Json& f : c["fdFlags"].as_array()) d.fd_flags.push_back(f.str());
    }
    if (!std::regex_match(d.name, name_pattern)) throw DeclareError(who + "invalid command name \"" + d.name + "\"");
    for (const Declared& prev : out) {
      if (prev.name == d.name) throw DeclareError(who + "command \"" + d.name + "\" is declared twice");
    }
    if (!d.transport.empty() && d.transport != "socket") {
      throw DeclareError(who + "invalid transport \"" + d.transport + "\"");
    }
    if (!d.fd_flags.empty() && d.transport != "socket") {
      throw DeclareError(who + "descriptor flags require socket transport");
    }
    for (const std::string& flag : d.fd_flags) {
      if (flag.rfind("--", 0) != 0 || flag.size() < 3) {
        throw DeclareError(who + "invalid descriptor flag \"" + flag + "\"");
      }
    }
    out.push_back(std::move(d));
  }
  return out;
}

std::string declared_names(const std::vector<Declared>& d) {
  std::string out;
  for (const Declared& c : d) {
    if (!out.empty()) out += ", ";
    out += c.name;
  }
  return out;
}

}  // namespace ext

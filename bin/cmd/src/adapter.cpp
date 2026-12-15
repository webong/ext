#include "adapter.hpp"

#include "canonical.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <regex>
#include <set>
#include <stdexcept>

namespace ext {

namespace {

const char* const kMetadataKey = "ctx.adapter/v1";
const char* const kContractName = "ext.adapter";
const char* const kApiVersion = "2.0";
const char* const kInvalid = "invalid plugin contract: ";
const char* const kNotFound = "no matching plugin: ";
const char* const kAmbiguous = "multiple matching plugins: ";
const char* const kMismatch = "plugin identity or contract mismatch: ";

enum class Kind { Text, List, Flag, Number };

// The keys of the ctx.adapter/v1 object and how each is typed.
const std::map<std::string, Kind>& metadata_kinds() {
  static const std::map<std::string, Kind> kinds = {
      {"display_name", Kind::Text}, {"description", Kind::Text}, {"runtime", Kind::Text},
      {"selector_key", Kind::Text}, {"stability", Kind::Text}, {"computer_hook_settings_file", Kind::Text},
      {"computer_hook_template", Kind::Text}, {"go_entry", Kind::Text}, {"program_roots", Kind::Text},
      {"surfaces", Kind::List}, {"supports", Kind::List}, {"engine", Kind::List}, {"role", Kind::List},
      {"extra_keys", Kind::List}, {"commands", Kind::List}, {"computer_commands", Kind::List},
      {"computer_capabilities", Kind::List}, {"computer_hook_events", Kind::List},
      {"computer_hook_default_events", Kind::List}, {"share_spaces", Kind::List},
      {"share_dependencies", Kind::List}, {"override_env", Kind::List}, {"dependencies_darwin", Kind::List},
      {"dependencies_linux", Kind::List}, {"dependencies_windows", Kind::List},
      {"selectable", Kind::Flag}, {"default_provider", Kind::Flag}, {"self_contained", Kind::Flag},
      {"browser_query_auto", Kind::Flag}, {"browser_query_priority", Kind::Number}};
  return kinds;
}

const std::set<std::string>& reserved_names() {
  static const std::set<std::string> names = {"browser", "container", "profile", "shell", "env", "image",
                                              "volume", "build", "adapter", "share", "computer", "manager",
                                              "credential"};
  return names;
}

bool valid_name(const std::string& s) { return std::regex_match(s, std::regex("^[a-z][a-z0-9_]*$")); }
bool valid_target(const std::string& s) { return std::regex_match(s, std::regex("^[a-z0-9][a-z0-9_]*$")); }

std::string trim(const std::string& s) {
  const char* space = " \t\n\v\f\r";
  const std::size_t a = s.find_first_not_of(space);
  if (a == std::string::npos) return "";
  return s.substr(a, s.find_last_not_of(space) - a + 1);
}

std::vector<std::string> split_list(const std::string& value) {
  std::vector<std::string> out;
  if (value.empty()) return out;
  std::size_t start = 0;
  for (;;) {
    const std::size_t comma = value.find(',', start);
    const std::string part = trim(value.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
    if (!part.empty()) out.push_back(part);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return out;
}

std::string join(const std::vector<std::string>& v) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) out += (i ? "," : "") + v[i];
  return out;
}

using Values = std::map<std::string, std::string>;

// The ctx.adapter/v1 object in its key/value form.
void metadata_values(const Json& object, Values& values) {
  const std::string prefix = std::string("metadata ") + kMetadataKey;
  if (!object.is_object()) throw std::runtime_error(prefix + ": json: cannot unmarshal into Go value of type map[string]json.RawMessage");
  for (const auto& [key, value] : object.as_object()) {
    const auto it = metadata_kinds().find(key);
    if (it == metadata_kinds().end()) throw std::runtime_error(prefix + " has unknown key \"" + key + "\"");
    switch (it->second) {
      case Kind::Text:
        if (!value.is_string()) throw std::runtime_error(prefix + ": " + key + " must be a string");
        values[key] = value.as_string();
        break;
      case Kind::List: {
        std::vector<std::string> list;
        if (!value.is_array()) throw std::runtime_error(prefix + ": " + key + " must be a list of strings");
        for (const Json& item : value.as_array()) {
          if (!item.is_string()) throw std::runtime_error(prefix + ": " + key + " must be a list of strings");
          const std::string& text = item.as_string();
          if (text.empty() || text.find_first_of(",\n") != std::string::npos || trim(text) != text) {
            throw std::runtime_error(prefix + ": " + key + " has an invalid entry \"" + text + "\"");
          }
          list.push_back(text);
        }
        values[key] = join(list);
        break;
      }
      case Kind::Flag:
        if (!value.is_bool()) throw std::runtime_error(prefix + ": " + key + " must be true or false");
        values[key] = value.as_bool() ? "true" : "false";
        break;
      case Kind::Number:
        if (!value.is_int()) throw std::runtime_error(prefix + ": " + key + " must be an integer");
        values[key] = std::to_string(value.as_int());
        break;
    }
  }
}

struct Dependency {
  std::string space, adapter, api_version;
  bool operator==(const Dependency& o) const { return space == o.space && adapter == o.adapter && api_version == o.api_version; }
  bool operator!=(const Dependency& o) const { return !(*this == o); }
};

struct AdapterInfo {
  std::string name, api_version;
  std::vector<std::string> capabilities, share_spaces;
  bool has(const std::string& c) const { return std::find(capabilities.begin(), capabilities.end(), c) != capabilities.end(); }
};

std::map<std::string, Dependency> parse_dependencies(const std::string& raw, const std::string& owner) {
  std::map<std::string, Dependency> out;
  for (const std::string& entry : split_list(raw)) {
    const std::size_t colon = entry.find(':');
    const std::string space = colon == std::string::npos ? entry : entry.substr(0, colon);
    const std::string target = colon == std::string::npos ? "" : entry.substr(colon + 1);
    const std::size_t at = target.find('@');
    const std::string name = at == std::string::npos ? target : target.substr(0, at);
    const std::string version = at == std::string::npos ? "" : target.substr(at + 1);
    if (colon == std::string::npos || at == std::string::npos || !valid_name(space) || !valid_name(name) ||
        reserved_names().count(name) || name == owner || version != kApiVersion || out.count(space)) {
      throw std::runtime_error("adapter " + owner + " has invalid dependency \"" + entry + "\"; expected space:name@" + kApiVersion);
    }
    out[space] = {space, name, version};
  }
  return out;
}

bool same_identity(const Json& a, const Json& b) {
  return a["id"].str() == b["id"].str() && a["revision"].str() == b["revision"].str() && a["version"].str() == b["version"].str();
}

// The share dependencies of one adapter on os/arch: the legacy per-platform lists, or the
// share_dependencies entries tied to the named ext.adapter share requirements. The two forms
// cannot be mixed.
std::map<std::string, Dependency> declared_dependencies(const Json& pm, const Values& values, const std::string& os,
                                                        const std::string& arch) {
  const std::string owner = pm["identity"]["id"].str();
  auto value = [&](const std::string& key) {
    const auto it = values.find(key);
    return it == values.end() ? std::string() : it->second;
  };
  std::map<std::string, Dependency> selected;
  const bool modern = !value("share_dependencies").empty();
  for (const char* platform : {"darwin", "linux", "windows"}) {
    const std::string raw = value(std::string("dependencies_") + platform);
    if (modern && !raw.empty()) throw std::runtime_error("adapter " + owner + " mixes share_dependencies and legacy dependencies");
    auto deps = parse_dependencies(raw, owner);
    if (platform == os) selected = deps;
  }
  struct Obligation {
    Dependency dep;
    std::string os, arch;
  };
  std::vector<Obligation> obligations;
  std::set<std::string> seen;
  const Json::Array none;
  const Json::Array& reqs = pm["requires"].is_array() ? pm["requires"].as_array() : none;
  for (const std::string& entry : split_list(value("share_dependencies"))) {
    const std::size_t colon = entry.find(':');
    const std::string space = colon == std::string::npos ? entry : entry.substr(0, colon);
    const std::string provider = colon == std::string::npos ? "" : entry.substr(colon + 1);
    if (colon == std::string::npos || !valid_name(space) || !valid_name(provider) || reserved_names().count(provider) ||
        provider == owner || seen.count(entry)) {
      throw std::runtime_error("adapter " + owner + " has invalid share dependency \"" + entry + "\"; expected space:provider");
    }
    seen.insert(entry);
    bool found = false;
    for (const Json& r : reqs) {
      const std::string id = r["identity"].is_object() ? r["identity"]["id"].str() : r["provider"].str();
      if (id != provider || r["contract"]["name"].str() != kContractName || r["operation"].str() != "share") continue;
      if (r["contract"]["version"].str() != kApiVersion) {
        throw std::runtime_error("adapter " + owner + " share dependency " + entry + " uses unsupported API " + r["contract"]["version"].str());
      }
      found = true;
      const Dependency dep{space, provider, r["contract"]["version"].str()};
      for (const Obligation& prior : obligations) {
        if (prior.dep.space == space && prior.dep != dep && (prior.os.empty() || r["os"].str().empty() || prior.os == r["os"].str()) &&
            (prior.arch.empty() || r["arch"].str().empty() || prior.arch == r["arch"].str())) {
          throw std::runtime_error("adapter " + owner + " has overlapping share dependencies for " + space);
        }
      }
      obligations.push_back({dep, r["os"].str(), r["arch"].str()});
      if ((!r["os"].str().empty() && r["os"].str() != os) || (!r["arch"].str().empty() && r["arch"].str() != arch)) continue;
      const auto prior = selected.find(space);
      if (prior != selected.end() && prior->second != dep) {
        throw std::runtime_error("adapter " + owner + " has ambiguous share dependency for " + space + " on " + os + "/" + arch);
      }
      selected[space] = dep;
    }
    if (!found) {
      throw std::runtime_error("adapter " + owner + " share dependency " + entry + " has no named ext.adapter share requirement");
    }
  }
  return selected;
}

}  // namespace

bool has_dependency_declarations(const Json& manifest) {
  const Json* raw = manifest["metadata"].find(kMetadataKey);
  if (!raw) return false;
  Values values;
  try {
    metadata_values(*raw, values);
  } catch (const std::exception&) {
    return true;
  }
  if (!values["share_dependencies"].empty()) return true;
  for (const char* platform : {"darwin", "linux", "windows"}) {
    if (!values[std::string("dependencies_") + platform].empty()) return true;
  }
  return false;
}

Json project_adapter_dependencies(const Json& manifests, const std::string& os, const std::string& arch) {
  if (!valid_target(os) || !valid_target(arch)) {
    throw std::runtime_error(std::string(kInvalid) + "adapter dependency target requires an operating system and architecture");
  }
  std::map<std::string, AdapterInfo> adapters;
  std::map<std::string, std::map<std::string, Dependency>> dependencies;
  for (const Json& pm : manifests.as_array()) {
    const Json* contract = nullptr;
    static const Json::Array no_contracts;
    for (const Json& c : pm["contracts"].is_array() ? pm["contracts"].as_array() : no_contracts) {
      if (c["name"].str() == kContractName) {
        if (contract) throw std::runtime_error(std::string(kInvalid) + "multiple adapter contracts for " + pm["identity"]["id"].str());
        contract = &c;
      }
    }
    if (!contract) continue;
    Values values;
    if (const Json* meta = pm["metadata"].find(kMetadataKey)) metadata_values(*meta, values);
    const std::string id = pm["identity"]["id"].str();
    if (adapters.count(id)) throw std::runtime_error(std::string(kAmbiguous) + "duplicate adapter " + id);
    AdapterInfo info;
    info.name = id;
    info.api_version = (*contract)["version"].str();
    for (const Json& op : (*contract)["operations"].is_array() ? (*contract)["operations"].as_array() : no_contracts) {
      info.capabilities.push_back(op["name"].str());
    }
    info.share_spaces = split_list(values.count("share_spaces") ? values["share_spaces"] : "");
    if (info.has("share") && info.share_spaces.empty()) info.share_spaces = {id};
    adapters[id] = info;
    dependencies[id] = declared_dependencies(pm, values, os, arch);
  }

  Json result = Json::array();
  for (const Json& original : manifests.as_array()) {
    Json pm = original;
    const std::string owner = pm["identity"]["id"].str();
    const auto found = dependencies.find(owner);
    if (found == dependencies.end() || found->second.empty()) {
      result.push(manifest_wire(pm));
      continue;
    }
    Json reqs = pm["requires"].is_array() ? pm["requires"] : Json::array();
    for (const auto& [space, dep] : found->second) {  // sorted by space
      const auto target = adapters.find(dep.adapter);
      if (target == adapters.end()) {
        throw std::runtime_error(std::string(kNotFound) + "adapter " + owner + " requires " + dep.space + ":" + dep.adapter + "@" + dep.api_version);
      }
      const AdapterInfo& info = target->second;
      if (info.name != dep.adapter || info.api_version != dep.api_version || !info.has("share") ||
          std::find(info.share_spaces.begin(), info.share_spaces.end(), dep.space) == info.share_spaces.end()) {
        throw std::runtime_error(std::string(kMismatch) + "adapter " + info.name + " does not satisfy " + dep.space + ":" +
                                 dep.adapter + "@" + dep.api_version);
      }
      Json identity;
      for (const Json& m : manifests.as_array()) {
        if (m["identity"]["id"].str() == dep.adapter) identity = m["identity"];
      }
      bool duplicate = false;
      for (const Json& r : reqs.as_array()) {
        // A foreign-target declaration cannot replace this target obligation from adapter metadata.
        if ((!r["os"].str().empty() && r["os"].str() != os) || (!r["arch"].str().empty() && r["arch"].str() != arch)) continue;
        if (r["contract"]["name"].str() == kContractName && r["contract"]["version"].str() == dep.api_version &&
            r["operation"].str() == "share" &&
            ((r["identity"].is_object() && same_identity(r["identity"], identity)) || r["provider"].str() == identity["id"].str())) {
          duplicate = true;
          break;
        }
      }
      if (!duplicate) {
        Json contract = Json::object();
        contract.set("name", kContractName).set("version", dep.api_version);
        Json edge = Json::object();
        edge.set("provider", identity["id"].str()).set("contract", contract).set("operation", "share");
        reqs.push(edge);
      }
    }
    pm.set("requires", reqs);
    result.push(manifest_wire(pm));
  }
  return result;
}

}  // namespace ext

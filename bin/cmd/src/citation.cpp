#include "citation.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <set>

#include "fsutil.hpp"
#include "home.hpp"
#include "targz.hpp"
#include "url.hpp"

namespace ext {

namespace {

[[noreturn]] void bad(const std::string& message) { throw CitationError("citation: " + message); }

bool all_of_regex(const std::string& s, const std::regex& re) { return std::regex_match(s, re); }

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// Member names match without regard to case; an unknown member is an error.
const Json* member(const Json& object, const std::string& name) {
  const Json* found = nullptr;
  for (const auto& [k, v] : object.as_object()) {
    if (lower(k) == name) found = &v;
  }
  return found;
}

void only(const Json& object, std::initializer_list<const char*> names, const std::string& where) {
  if (!object.is_object()) bad("a " + where + " must be an object");
  for (const auto& [k, v] : object.as_object()) {
    bool known = false;
    for (const char* n : names) known = known || lower(k) == n;
    if (!known) bad("json: unknown field \"" + k + "\"");
  }
}

std::string text_of(const Json* v, const char* name) {
  if (!v || v->is_null()) return "";
  if (!v->is_string()) bad(std::string("json: cannot unmarshal into string field ") + name);
  return v->as_string();
}

std::vector<std::string> strings_of(const Json* v, const char* name) {
  std::vector<std::string> out;
  if (!v || v->is_null()) return out;
  if (!v->is_array()) bad(std::string("json: cannot unmarshal into []string field ") + name);
  for (const Json& item : v->as_array()) {
    if (!item.is_string()) bad(std::string("json: cannot unmarshal into string element of ") + name);
    out.push_back(item.as_string());
  }
  return out;
}

Json strings_json(const std::vector<std::string>& v) {
  Json out = Json::array();
  for (const std::string& s : v) out.push(s);
  return out;
}

}  // namespace

std::vector<std::string> Asset::driver_names() const {
  std::vector<std::string> out;
  if (cgo) out.push_back(kDriverCGo);
  if (purego) out.push_back(kDriverPureGo);
  if (c2go) out.push_back(kDriverC2Go);
  return out;
}

Json Asset::to_json() const {
  Json out = Json::object();
  out.set("targets", strings_json(targets)).set("url", url).set("sha256", sha256);
  if (!root.empty()) out.set("root", root);
  Json drivers = Json::object();
  if (cgo) {
    Json d = Json::object();
    d.set("include", cgo->include).set("static", cgo->static_);
    if (!cgo->cflags.empty()) d.set("cflags", strings_json(cgo->cflags));
    if (!cgo->ldflags.empty()) d.set("ldflags", strings_json(cgo->ldflags));
    drivers.set("cgo", d);
  }
  if (purego) {
    Json d = Json::object();
    d.set("shared", purego->shared);
    drivers.set("purego", d);
  }
  if (c2go) {
    Json d = Json::object();
    d.set("go", c2go->go);
    drivers.set("c2go", d);
  }
  out.set("drivers", drivers);
  return out;
}

Json Selection::to_json() const {
  Json out = Json::object();
  out.set("target", target).set("driver", driver).set("asset", asset.to_json());
  return out;
}

Citation parse_citation(const std::string& text) {
  Json doc;
  try {
    doc = Json::parse(text);
  } catch (const JsonError& e) {
    const std::string message = e.what();
    if (message.find("trailing") != std::string::npos) bad("expected exactly one JSON document");
    bad(message);
  }
  only(doc, {"schema", "library", "version", "assets"}, "library.Citation");
  Citation c;
  c.schema = text_of(member(doc, "schema"), "schema");
  c.library = text_of(member(doc, "library"), "library");
  c.version = text_of(member(doc, "version"), "version");
  if (const Json* assets = member(doc, "assets"); assets && !assets->is_null()) {
    if (!assets->is_array()) bad("json: cannot unmarshal into []library.Asset");
    for (const Json& a : assets->as_array()) {
      only(a, {"targets", "url", "sha256", "root", "drivers"}, "library.Asset");
      Asset asset;
      asset.targets = strings_of(member(a, "targets"), "targets");
      asset.url = text_of(member(a, "url"), "url");
      asset.sha256 = text_of(member(a, "sha256"), "sha256");
      asset.root = text_of(member(a, "root"), "root");
      if (const Json* d = member(a, "drivers"); d && !d->is_null()) {
        only(*d, {"cgo", "purego", "c2go"}, "library.Drivers");
        if (const Json* g = member(*d, "cgo"); g && !g->is_null()) {
          only(*g, {"include", "static", "cflags", "ldflags"}, "library.CGoFiles");
          CGoFiles f;
          f.include = text_of(member(*g, "include"), "include");
          f.static_ = text_of(member(*g, "static"), "static");
          f.cflags = strings_of(member(*g, "cflags"), "cflags");
          f.ldflags = strings_of(member(*g, "ldflags"), "ldflags");
          asset.cgo = f;
        }
        if (const Json* g = member(*d, "purego"); g && !g->is_null()) {
          only(*g, {"shared"}, "library.PureGoFiles");
          asset.purego = PureGoFiles{text_of(member(*g, "shared"), "shared")};
        }
        if (const Json* g = member(*d, "c2go"); g && !g->is_null()) {
          only(*g, {"go"}, "library.C2GoFiles");
          asset.c2go = C2GoFiles{text_of(member(*g, "go"), "go")};
        }
      }
      c.assets.push_back(std::move(asset));
    }
  }
  c.validate();
  return c;
}

Citation read_citation(const std::string& file) {
  if (!is_regular_file(file)) throw CitationError("open " + file + ": no such file or directory");
  return parse_citation(read_bounded(file, 8u << 20));
}

void Citation::validate() const {
  static const std::regex library_name("^[a-z][a-z0-9_]{0,63}$");
  static const std::regex target_name("^[a-z0-9]+/[a-z0-9]+$");
  static const std::regex digest("^[0-9a-f]{64}$");
  if (schema != kCitationSchema) bad("schema \"" + schema + "\", want \"" + kCitationSchema + "\"");
  if (!all_of_regex(library, library_name)) bad("library \"" + library + "\" is not a C prefix");
  if (version.empty() || version.find_first_of("/\\ ") != std::string::npos) bad("version \"" + version + "\"");
  std::set<std::string> seen;
  for (std::size_t i = 0; i < assets.size(); ++i) {
    const Asset& a = assets[i];
    const std::string at = "asset " + std::to_string(i);
    if (a.targets.empty()) bad(at + " has no targets");
    const std::vector<std::string> drivers = a.driver_names();
    if (drivers.empty()) bad(at + " serves no driver");
    for (const std::string& t : a.targets) {
      if (!all_of_regex(t, target_name)) bad(at + ": target \"" + t + "\" is malformed");
      for (const std::string& d : drivers) {
        if (!seen.insert(t + " " + d).second) bad(at + ": " + d + " for " + t + " is served twice");
      }
    }
    std::optional<Url> u = parse_url(a.url);
    if (!u || u->scheme != "https" || u->host().empty() || u->has_userinfo() || u->has_fragment) {
      bad(at + ": url must be plain https");
    }
    if (!all_of_regex(a.sha256, digest)) bad(at + ": sha256 must be 64 lowercase hex digits");
    std::vector<std::string> paths{a.root};
    if (a.cgo) {
      if (a.cgo->include.empty() || a.cgo->static_.empty()) bad(at + ": cgo needs include and static");
      paths.push_back(a.cgo->include);
      paths.push_back(a.cgo->static_);
    }
    if (a.purego) {
      if (a.purego->shared.empty()) bad(at + ": purego needs shared");
      paths.push_back(a.purego->shared);
    }
    if (a.c2go) {
      if (a.c2go->go.empty()) bad(at + ": c2go needs go");
      paths.push_back(a.c2go->go);
    }
    for (const std::string& p : paths) {
      if (!p.empty() && !local_path(p)) bad(at + ": path \"" + p + "\" leaves the archive");
    }
  }
}

const Asset& Citation::asset(const std::string& target, const std::string& driver) const {
  for (const Asset& a : assets) {
    const std::vector<std::string> names = a.driver_names();
    if (std::find(a.targets.begin(), a.targets.end(), target) != a.targets.end() &&
        std::find(names.begin(), names.end(), driver) != names.end()) {
      return a;
    }
  }
  throw CitationError(library + " " + version + ": " + driver + " for " + target +
                      ": the citation publishes no build for this target");
}

std::vector<Selection> plan_selections(const Citation& citation, const std::vector<std::string>& drivers,
                                       const std::vector<std::string>& targets) {
  citation.validate();
  if (drivers.empty() || targets.empty()) throw CitationError("fetch: drivers and targets are required");
  std::set<std::string> seen_drivers;
  for (const std::string& d : drivers) {
    if (d != kDriverCGo && d != kDriverC2Go && d != kDriverPureGo) throw CitationError("fetch: unknown driver \"" + d + "\"");
    if (!seen_drivers.insert(d).second) throw CitationError("fetch: duplicate driver \"" + d + "\"");
  }
  std::set<std::string> seen_targets;
  std::vector<Selection> out;
  for (const std::string& t : targets) {
    if (!seen_targets.insert(t).second) throw CitationError("fetch: duplicate target \"" + t + "\"");
    for (const std::string& d : drivers) {
      try {
        out.push_back({t, d, citation.asset(t, d)});
      } catch (const CitationError& e) {
        throw CitationError("fetch: " + citation.library + " " + citation.version + " publishes no " + d + " build for " + t +
                            ": " + e.what());
      }
    }
  }
  return out;
}

}  // namespace ext

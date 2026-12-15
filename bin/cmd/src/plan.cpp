#include "plan.hpp"

#include <algorithm>
#include <set>

#include "adapter.hpp"
#include "home.hpp"
#include "ledger.hpp"

namespace ext {

namespace {

constexpr std::size_t kMaxManifest = 4u << 20;

Json resolve_input(const Json& manifests) {
  Json in = Json::object();
  in.set("packages", manifests).set("os", platform_os()).set("arch", platform_arch());
  return in;
}

std::string read_candidate(const std::string& dir, std::string* manifest_path) {
  std::string path = join_path(dir, "ext.json");
  if (!is_regular_file(path)) path = join_path(dir, "plugin.json");
  *manifest_path = path;
  std::optional<std::string> text = read_file(path);
  if (!text) throw std::runtime_error(path + ": no such file");
  if (text->size() > kMaxManifest) throw std::runtime_error("candidate manifest exceeds limit");
  return *text;
}

}  // namespace

// The runtime descriptor of a manifest: identity and contracts.
Json descriptor_of(const Json& manifest) {
  Json d = Json::object();
  d.set("apiVersion", "ext.io.pc/v1").set("identity", manifest["identity"]).set("contracts", manifest["contracts"]);
  if (manifest.find("reverse")) d.set("reverse", manifest["reverse"]);
  return d;
}


Json resolve_plan(const PackageStore& store, const std::string& without, const std::string& with,
                  const std::vector<Peer>& peers) {
  Json report = Json::object();
  report.set("status", "").set("plan", Json::object()).set("issues", Json::array()).set("unapproved", Json::array());

  Json manifests = Json::array();
  for (const Installed& p : store.list()) manifests.push(p.manifest);

  if (!without.empty() || !with.empty()) {
    try {
      report.set("previous", library_call("package.resolve_for", resolve_input(project_adapter_dependencies(manifests, platform_os(), platform_arch()))));
    } catch (const std::exception&) {
    }
  }

  std::string candidate_id;
  if (!with.empty()) {
    std::string path;
    std::string text = read_candidate(with, &path);
    Json verify = Json::object();
    verify.set("manifest", Json::parse(text)).set("root", with);
    library_call("package_verify", verify);
    Json candidate = Json::parse(text);
    candidate_id = candidate["identity"]["id"].str();
    Json next = Json::array();
    for (const Json& m : manifests.as_array()) {
      if (m["identity"]["id"].str() != candidate_id) next.push(m);
    }
    next.push(candidate);
    manifests = std::move(next);
  }
  if (!without.empty()) {
    bool found = false;
    Json next = Json::array();
    for (const Json& m : manifests.as_array()) {
      if (m["identity"]["id"].str() == without) found = true;
      else next.push(m);
    }
    if (!found) throw std::runtime_error("package " + without + " not found");
    manifests = std::move(next);
  }

  std::set<std::string> local;
  for (const Json& m : manifests.as_array()) local.insert(m["identity"]["id"].str());
  std::set<std::string> external;
  for (const Peer& peer : peers) {
    const std::string id = peer.descriptor()["identity"]["id"].str();
    if (local.count(id)) continue;
    if (external.count(id)) throw std::runtime_error("multiple live sessions for provider " + id);
    external.insert(id);
    manifests.push(peer.manifest());
  }

  auto& list = manifests.as_array();
  std::sort(list.begin(), list.end(),
            [](const Json& a, const Json& b) { return a["identity"]["id"].str() < b["identity"]["id"].str(); });
  for (const Json& m : list) {
    try {
      library_call("package.validate", m);
    } catch (const EngineError& e) {
      throw std::runtime_error("package " + m["identity"]["id"].str() + ": " + e.what());
    }
  }

  manifests = project_adapter_dependencies(manifests, platform_os(), platform_arch());
  const Json::Array& plist = manifests.as_array();
  try {
    report.set("plan", library_call("package.resolve_for", resolve_input(manifests)));
    report.set("status", "ok");
  } catch (const EngineError& e) {
    report.set("status", e.code);
  }

  Json descriptors = Json::array();
  for (const Json& m : plist) descriptors.push(descriptor_of(m));
  const std::string trust_path = join_path(store.root(), kTrustFile);
  for (const Json& m : plist) {
    const Json& requires_ = m["requires"];
    for (const Json& requirement : requires_.is_array() ? requires_.as_array() : Json::Array{}) {
      Json in = Json::object();
      in.set("candidates", descriptors).set("requirement", requirement);
      try {
        library_call("descriptor.select", in);
      } catch (const EngineError& e) {
        Json issue = Json::object();
        issue.set("consumer", m["identity"]).set("requirement", requirement).set("status", e.code);
        report.ref("issues").push(issue);
      }
    }
    const std::string id = m["identity"]["id"].str();
    // A peer's bytes are approved by the host that runs it.
    if (external.count(id)) continue;
    std::string digest;
    if (!candidate_id.empty() && id == candidate_id) {
      Json in = Json::object();
      in.set("root", with);
      digest = library_call("directory_digest", in).str();
    } else {
      digest = store.digest(id);
    }
    Json in = Json::object();
    in.set("path", trust_path).set("scope", kCommandScope).set("id", id).set("digest", digest);
    if (library_call("trust_state", in).str() != "trusted") {
      report.ref("unapproved").push(m["identity"]);
    }
  }
  return report;
}

void check_invocation(const PackageStore& store, const std::string& id, const std::vector<Peer>& peers) {
  Json report = resolve_plan(store, "", "", peers);
  if (report["status"].str() != "ok") {
    throw std::runtime_error("unresolved package dependencies (" + report["status"].str() + "); run ext package plan");
  }
  std::set<std::string> needed{id};
  const Json& bindings = report["plan"]["bindings"];
  for (bool changed = true; changed;) {
    changed = false;
    for (const Json& b : bindings.is_array() ? bindings.as_array() : Json::Array{}) {
      if (needed.count(b["consumer"]["id"].str()) && !needed.count(b["provider"]["id"].str())) {
        needed.insert(b["provider"]["id"].str());
        changed = true;
      }
    }
  }
  for (const Json& u : report["unapproved"].as_array()) {
    if (needed.count(u["id"].str())) {
      throw std::runtime_error("required package " + u["id"].str() +
                               " is not approved; review it before ext package trust");
    }
  }
}

void check_replacement(const PackageStore& store, const std::string& dir) {
  std::string path;
  std::string text = read_candidate(dir, &path);
  Json candidate = Json::parse(text);
  const std::string id = candidate["identity"]["id"].str();
  std::vector<Installed> installed = store.list();
  bool replacement = false;
  for (const Installed& p : installed) replacement = replacement || p.name() == id;
  if (!replacement) return;
  for (const Installed& p : installed) {
    if (!p.has_requirements()) continue;
    Json report = resolve_plan(store, "", dir);
    if (report["status"].str() != "ok") {
      throw std::runtime_error("package change leaves unresolved dependencies (" + report["status"].str() +
                               "); inspect ext package plan --with " + dir);
    }
    return;
  }
}

void check_removal(const PackageStore& store, const std::string& id) {
  Listing listing = store.list_unverified();
  for (const Installed& p : listing.packages) {
    if (p.name() == id || !p.has_requirements()) continue;
    Json report = resolve_plan(store, id, "");
    if (report["status"].str() != "ok") {
      throw std::runtime_error("removal leaves unresolved dependencies (" + report["status"].str() +
                               "); inspect ext package plan --without " + id + ", or remove --force");
    }
    return;
  }
}

// Whether the peer's descriptor could serve the requirement on this platform.
static bool peer_matches(const Peer& peer, const Json& requirement) {
  if ((!requirement["os"].str().empty() && requirement["os"].str() != platform_os()) ||
      (!requirement["arch"].str().empty() && requirement["arch"].str() != platform_arch())) {
    return false;
  }
  Json candidates = Json::array();
  candidates.push(peer.descriptor());
  Json in = Json::object();
  in.set("candidates", candidates).set("requirement", requirement);
  try {
    library_call("descriptor.select", in);
    return true;
  } catch (const EngineError&) {
    return false;
  }
}

void check_requirements(const PackageStore& store) {
  for (const Installed& p : store.list()) {
    if (!p.has_requirements()) continue;
    Json report = resolve_plan(store);
    if (report["status"].str() == "not_found") {
      // A provider another ext process serves can satisfy what is missing here.
      try {
        const std::vector<Peer> live = live_peers(ledger_path(store.home()));
        std::vector<Peer> candidates;
        for (const Peer& peer : live) {
          for (const Json& issue : report["issues"].as_array()) {
            if (issue["status"].str() == "not_found" && peer_matches(peer, issue["requirement"])) {
              candidates.push_back(peer);
              break;
            }
          }
        }
        if (!candidates.empty()) report = resolve_plan(store, "", "", candidates);
      } catch (const std::exception&) {
        // Without a readable directory the plan stands as it was.
      }
    }
    if (report["status"].str() != "ok") {
      throw std::runtime_error("unresolved package dependencies (" + report["status"].str() +
                               "); run ext package plan");
    }
    return;
  }
}

}  // namespace ext

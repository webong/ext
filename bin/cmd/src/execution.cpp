#include "execution.hpp"

#include <chrono>

#include "home.hpp"

namespace ext {

namespace {

Json result(Json payload) {
  Json a = Json::object();
  a.set("payload", std::move(payload));
  return a;
}

// The description's default error for a provider that could not be reached.
Json failure(const char* message) {
  Json e = Json::object();
  e.set("code", "unavailable").set("message", message);
  Json a = Json::object();
  a.set("error", e);
  return a;
}

}  // namespace

std::unique_ptr<ExecutionGraph> ExecutionGraph::open(const PackageStore& store, const GraphOptions& options) {
  if (!options.review) throw std::runtime_error("provider graph requires package review");
  std::unique_ptr<ExecutionGraph> g(new ExecutionGraph());
  g->options_ = options;

  Object packages = store.open();
  Json rows = Json::array();
  std::map<std::string, Json> by_id;
  const Json listing = packages.call("list");
  for (const Json& listed : listing.as_array()) {
    Json row = Json::object();
    row.set("manifest", listed["manifest"]).set("directory", listed["directory"]);
    rows.push(row);
    by_id[listed["manifest"]["identity"]["id"].str()] = listed["manifest"];
  }
  const auto selected = by_id.find(options.root_id);
  if (selected == by_id.end()) throw std::runtime_error("provider " + options.root_id + " not found");

  std::map<std::string, Json> installed_identity;
  for (const auto& [id, manifest] : by_id) installed_identity[id] = manifest["identity"];
  for (const Peer& peer : options.peers) {
    const Json& identity = peer.descriptor()["identity"];
    const std::string id = identity["id"].str();
    if (by_id.count(id)) continue;  // the installed package has precedence
    if (peer.digest.empty()) throw std::runtime_error("invalid peer advertisement for " + id);
    const Json manifest = peer.manifest();
    Json binding = Json::object();
    binding.set("host", peer.session()["namespace"]).set("digest", peer.digest);
    Json row = Json::object();
    row.set("manifest", manifest).set("binding", binding);
    rows.push(row);
    by_id[id] = manifest;
    g->external_[identity_key(identity)] = peer;
  }

  Json root = Json::object();
  root.set("identity", selected->second["identity"]).set("contract", options.contract);
  const char* tmp = std::getenv("TMPDIR");
  Json config = Json::object();
  config.set("object", "execution_graph")
      .set("packages", rows)
      .set("os", platform_os())
      .set("arch", platform_arch())
      .set("max_hosts", 128)
      .set("temp_root", tmp && *tmp ? tmp : "/tmp")
      .set("root", root)
      .set("layout", PackageStore::layout());
  g->root_ = std::make_unique<Object>(Object::open(config));
  if (!g->external_.empty()) g->directory_ = std::make_unique<Directory>(options.ledger_path);

  ExecutionGraph* self = g.get();
  g->pump_ = std::make_unique<EventPump>(
      *g->root_,
      [self](const Json& event) -> Json {
        const std::string kind = event["kind"].str();
        const Json& data = event["data"];
        if (kind == "reverse_authorize") {
          Json answer = Json::object();
          answer.set("allow", self->options_.authorize && self->options_.authorize(data["consumer"], data["provider"], data["request"]));
          return answer;
        }
        if (kind == "backend_connect" || kind == "backend_invoke") {
          const auto it = self->external_.find(identity_key(data["identity"]));
          if (it == self->external_.end() || !self->directory_) return failure("external provider connection failed");
          try {
            if (kind == "backend_connect") return result(self->directory_->handshake(it->second, self->options_.cancel));
            return result(self->directory_->invoke(it->second, data["request"], self->options_.cancel));
          } catch (const std::exception&) {
            return failure(kind == "backend_connect" ? "external provider connection failed"
                                                      : "external provider invocation failed");
          }
        }
        return Json();
      },
      true);

  try {
    const Json plan = g->root_->call("plan");
    Json reviews = Json::array();
    std::vector<std::string> seen;
    for (const Json& node : plan["nodes"].as_array()) {
      if (options.cancel && *options.cancel) throw std::runtime_error("context canceled");
      const Json& identity = node["identity"];
      const std::string key = identity_key(identity);
      if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
      seen.push_back(key);
      const auto manifest = by_id.find(identity["id"].str());
      if (manifest == by_id.end() || identity_key(manifest->second["identity"]) != key) {
        throw std::runtime_error("native plan package identity changed");
      }
      std::string digest;
      const auto peer = g->external_.find(key);
      digest = peer != g->external_.end() ? peer->second.digest : options.review(manifest->second);
      if (digest.empty()) throw std::runtime_error("review of " + identity["id"].str() + " returned no digest");
      Json review = Json::object();
      review.set("identity", identity).set("digest", digest);
      reviews.push(review);
    }
    Json start = Json::object();
    start.set("reviews", reviews).set("timeout_ms", options.timeout_ms);
    try {
      g->root_->call("start", start);
    } catch (const std::exception&) {
      if (options.cancel && *options.cancel) throw std::runtime_error("context canceled");
      throw;
    }
    if (options.cancel && *options.cancel) throw std::runtime_error("context canceled");
    if (!options.ledger_path.empty()) {
      std::lock_guard<std::mutex> lock(g->mu_);
      if (g->closed_) throw std::runtime_error("context canceled");
      g->publication_ = GraphPublication::publish(*g->root_, options.ledger_path, g->external_);
    }
  } catch (...) {
    g->close();
    throw;
  }
  return g;
}

Json ExecutionGraph::session_of(const Json& identity, const Json& contract) {
  const Json sessions = root_->call("observe");
  for (const Json& s : sessions.as_array()) {
    if (identity_key(s["identity"]) == identity_key(identity) && s["contract"]["name"].str() == contract["name"].str() &&
        s["contract"]["version"].str() == contract["version"].str()) {
      return s["session"];
    }
  }
  return Json();
}

void ExecutionGraph::close() {
  std::lock_guard<std::mutex> lock(mu_);
  if (closed_) return;
  closed_ = true;
  bool clean = true;
  if (root_) root_->close();
  if (pump_) pump_->stop();
  // Observations are never cleared until native shutdown has succeeded.
  if (publication_ && clean) {
    try {
      publication_->finish();
    } catch (const std::exception& e) {
      close_error_ = e.what();
    }
  }
  publication_.reset();
}

ExecutionGraph::~ExecutionGraph() { close(); }

}  // namespace ext

#include "platform.hpp"
#include "publication.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>

namespace ext {

namespace {

std::string random_token() {
  unsigned char bytes[16] = {};
  std::ifstream urandom("/dev/urandom", std::ios::binary);
  urandom.read(reinterpret_cast<char*>(bytes), sizeof bytes);
  if (!urandom) throw std::runtime_error("random: cannot read entropy");
  static const char* hex = "0123456789abcdef";
  std::string out;
  for (unsigned char b : bytes) {
    out += hex[b >> 4];
    out += hex[b & 15];
  }
  return out;
}

// UTC with nanoseconds, trailing zeros trimmed (RFC 3339 with nanoseconds).
std::string rfc3339_nano_now() {
  const auto now = std::chrono::system_clock::now();
  const auto secs = std::chrono::time_point_cast<std::chrono::seconds>(now);
  const long nanos = static_cast<long>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - secs).count());
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
  utc_time(t, &tm);
  char base[32];
  std::strftime(base, sizeof base, "%Y-%m-%dT%H:%M:%S", &tm);
  char frac[16];
  std::snprintf(frac, sizeof frac, ".%09ld", nanos);
  std::string f = frac;
  while (!f.empty() && f.back() == '0') f.pop_back();
  if (f == ".") f.clear();
  return std::string(base) + f + "Z";
}

}  // namespace

std::string identity_key(const Json& identity) {
  return identity["id"].str() + "\n" + identity["revision"].str() + "\n" + identity["version"].str();
}

std::unique_ptr<GraphPublication> GraphPublication::publish(Object& graph, const std::string& ledger_path,
                                                            const std::map<std::string, Peer>& peers) {
  Json config = Json::object();
  config.set("object", "store").set("backend", "file").set("path", ledger_path);
  std::unique_ptr<GraphPublication> p(new GraphPublication(LedgerObject::open(config)));
  p->path_ = ledger_path;
  p->ns_ = "ext.execution." + random_token();

  const Json sessions = graph.call("observe");
  Json refs = Json::array();
  std::map<std::string, Json> peer_refs;
  for (const Json& session : sessions.as_array()) {
    if (!session["pid"].is_int()) {
      refs.push(Json());
      const auto it = peers.find(identity_key(session["identity"]));
      if (it != peers.end()) peer_refs[session["session"].str()] = it->second.session();
      continue;
    }
    const std::int64_t pid = session["pid"].as_int();
    Json collect = Json::object();
    collect.set("what", "process").set("pid", pid).set("resource_limit", 1);
    const Json observed = ledger_library_call("collect", collect);
    const Json& processes = observed["processes"];
    if (!processes.is_array() || processes.as_array().size() != 1 || processes.as_array()[0]["pid"].as_int() != pid) {
      throw std::runtime_error("execution process disappeared before publication");
    }
    Json identity_in = Json::object();
    identity_in.set("host_id", observed["host_id"]).set("pid", pid).set("start_id", processes.as_array()[0]["start_id"]);
    Json ref = ledger_library_call("process_identity", identity_in);
    ref.set("session", session["session"]);
    refs.push(ref);
  }

  Json snapshot = Json::object();
  snapshot.set("namespace", p->ns_).set("processes", refs);
  Json projection = graph.call("snapshot", snapshot);
  Json schema = projection["schema"];
  Json vertices = projection["transaction"]["vertices"].is_array() ? projection["transaction"]["vertices"] : Json::array();
  Json edges = projection["transaction"]["edges"].is_array() ? projection["transaction"]["edges"] : Json::array();
  for (Json& vertex : vertices.as_array()) {
    const auto it = peer_refs.find(vertex["id"].str());
    if (it != peer_refs.end()) vertex.ref("attributes").set("reference", it->second);
  }
  schema.ref("kinds");
  if (!schema["kinds"].is_array()) schema.set("kinds", Json::array());
  schema.ref("kinds").push(p->ns_ + "/owner");
  Json owner_attributes = Json::object();
  owner_attributes.set("pid", static_cast<std::int64_t>(getpid())).set("state", "observed").set("observed_at", rfc3339_nano_now());
  p->owner_ = Json::object();
  p->owner_.set("id", "owner").set("kind", p->ns_ + "/owner").set("attributes", owner_attributes);
  vertices.push(p->owner_);

  Json reg = Json::object();
  reg.set("schema", schema);
  p->store_.call("register", reg);
  Json transaction = Json::object();
  transaction.set("namespace", p->ns_).set("expected_revision", 0).set("vertices", vertices).set("edges", edges);
  Json reconcile = Json::object();
  reconcile.set("transaction", transaction);
  const Json commit = p->store_.call("reconcile", reconcile);
  p->revision_ = commit["revision"].as_int();
  return p;
}

void GraphPublication::finish() {
  Json& attributes = owner_.ref("attributes");
  attributes.set("state", "closed").set("closed_at", rfc3339_nano_now());
  Json vertices = Json::array();
  vertices.push(owner_);
  Json transaction = Json::object();
  transaction.set("namespace", ns_).set("expected_revision", revision_).set("vertices", vertices).set("edges", Json::array());
  Json reconcile = Json::object();
  reconcile.set("transaction", transaction);
  store_.call("reconcile", reconcile);
}

}  // namespace ext

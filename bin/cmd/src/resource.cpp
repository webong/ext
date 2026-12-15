#include "resource.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <ostream>
#include <thread>

#include "engine.hpp"
#include "execution.hpp"
#include "ledger.hpp"
#include "peer.hpp"
#include "home.hpp"
#include "lock.hpp"
#include "plan.hpp"

namespace ext {

namespace {

const char* const kUsage =
    "usage: ext resource providers | list|inspect|call <provider-id> <request-json> [--allow-dependency <grant-json>]...";
constexpr std::size_t kMaxRequest = 1u << 20;
constexpr int kTimeoutMs = 5000;

std::atomic<bool> g_interrupted{false};
void on_interrupt(int) { g_interrupted = true; }

Json resource_ref() {
  Json c = Json::object();
  c.set("name", "ext.resource").set("version", "v1");
  return c;
}

Json requirement(const std::string& op) {
  Json r = Json::object();
  r.set("contract", resource_ref()).set("operation", op);
  return r;
}

// descriptor.select over one candidate; false when it does not offer the operation.
bool offers(const Json& descriptor, const std::string& op) {
  Json candidates = Json::array();
  candidates.push(descriptor);
  Json in = Json::object();
  in.set("candidates", candidates).set("requirement", requirement(op));
  try {
    library_call("descriptor.select", in);
    return true;
  } catch (const EngineError& e) {
    if (e.code == "not_found") return false;
    throw;
  }
}

// Whether descriptor offers operation of contract (name and version).
bool offers_operation(const Json& descriptor, const Json& contract, const std::string& operation) {
  Json candidates = Json::array();
  candidates.push(descriptor);
  Json requirement = Json::object();
  Json ref = Json::object();
  ref.set("name", contract["name"]).set("version", contract["version"]);
  requirement.set("contract", ref).set("operation", operation);
  Json in = Json::object();
  in.set("candidates", candidates).set("requirement", requirement);
  try {
    library_call("descriptor.select", in);
    return true;
  } catch (const EngineError& e) {
    if (e.code == "not_found") return false;
    throw;
  }
}

bool same_identity(const Json& a, const Json& b) {
  return a["id"].str() == b["id"].str() && a["revision"].str() == b["revision"].str() &&
         a["version"].str() == b["version"].str();
}

std::string remote_error(const Json& error) { return "plugin: " + error["code"].str() + ": " + error["message"].str(); }

void only_keys(const Json& object, std::initializer_list<const char*> allowed, const std::string& what) {
  if (!object.is_object()) throw std::runtime_error(what + " must be an object");
  for (const auto& [key, value] : object.as_object()) {
    (void)value;
    if (std::find_if(allowed.begin(), allowed.end(), [&](const char* a) { return key == a; }) == allowed.end()) {
      throw std::runtime_error("unknown field \"" + key + "\" in " + what);
    }
  }
}

// One --allow-dependency grant: the provider's complete identity, a contract and an
// operation. It authorizes that reverse call for this invocation only.
Json parse_grant(const std::string& text) {
  Json grant = Json::parse(text);
  only_keys(grant, {"provider", "contract", "operation"}, "grant");
  only_keys(grant["provider"], {"id", "revision", "version"}, "grant provider");
  only_keys(grant["contract"], {"name", "version"}, "grant contract");
  Json operation = Json::object();
  operation.set("name", grant["operation"]);
  Json operations = Json::array();
  operations.push(operation);
  Json contract = Json::object();
  contract.set("name", grant["contract"]["name"])
      .set("version", grant["contract"]["version"])
      .set("operations", operations);
  Json contracts = Json::array();
  contracts.push(contract);
  Json descriptor = Json::object();
  descriptor.set("apiVersion", "ext.io.pc/v1").set("identity", grant["provider"]).set("contracts", contracts);
  library_call("descriptor.validate", descriptor);
  return grant;
}

std::vector<Json> parse_grants(const Args& args) {
  if (args.size() % 2 != 0 || args.size() > 128) {
    throw std::runtime_error("expected at most 64 --allow-dependency <grant-json> pairs");
  }
  std::vector<Json> grants;
  for (std::size_t i = 0; i < args.size(); i += 2) {
    if (args[i] != "--allow-dependency" || args[i + 1].size() > 4096) {
      throw std::runtime_error("invalid dependency grant option");
    }
    Json grant;
    try {
      grant = parse_grant(args[i + 1]);
    } catch (const std::exception& e) {
      throw std::runtime_error(std::string("dependency grant: ") + e.what());
    }
    for (const Json& seen : grants) {
      if (seen == grant) throw std::runtime_error("duplicate dependency grant");
    }
    grants.push_back(grant);
  }
  return grants;
}

}  // namespace

int ResourceManager::run(const Args& args, Streams& io) {
#ifdef _WIN32
  io.err << "ext: resource is not supported on Windows yet\n";
  return 1;
#else
  if (args.size() >= 3 && (args[0] == "list" || args[0] == "inspect" || args[0] == "call")) {
    std::vector<Json> grants;
    try {
      grants = parse_grants(Args(args.begin() + 3, args.end()));
    } catch (const std::exception& e) {
      io.err << "ext: resource: " << e.what() << '\n';
      return 2;
    }
    try {
      io.out << invoke(args[0], args[1], args[2], grants).dump_go() << '\n';
    } catch (const std::exception& e) {
      io.err << "ext: resource: " << e.what() << '\n';
      return 1;
    }
    return 0;
  }
  if (args.size() != 1 || args[0] != "providers") {
    io.err << kUsage << '\n';
    return 2;
  }
  try {
    io.out << providers().dump_go() << '\n';
  } catch (const std::exception& e) {
    io.err << "ext: resource providers: " << e.what() << '\n';
    return 1;
  }
  return 0;
#endif
}

Json ResourceManager::providers() const {
  std::vector<std::pair<std::string, Json>> found;
  for (const Installed& p : store_.list()) {
    const Json descriptor = descriptor_of(p.manifest);
    if (offers(descriptor, "list") && offers(descriptor, "inspect")) found.emplace_back(p.name(), descriptor);
  }
  std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  Json out = Json::array();
  for (const auto& [id, descriptor] : found) {
    Json provider = Json::object();
    provider.set("descriptor", descriptor).set("observation", "manifest");
    out.push(provider);
  }
  return out;
}

// Explicit discovery or a resource-bound call. Inspection and invocation share a graph
// and the writer lock, held through the bounded invocation so another writer cannot
// revoke or replace a checked package mid-launch. Reverse calls require explicit grants.
Json ResourceManager::invoke(const std::string& original_op, const std::string& id, const std::string& request_text,
                             const std::vector<Json>& grants) const {
  if (request_text.size() > kMaxRequest) throw std::runtime_error("resource request exceeds 1 MiB");
  std::string op = original_op;
  Json request = Json::parse(request_text);
  Json invocation;
  const bool is_call = op == "call";
  if (is_call) {
    library_call("resource.call.request.validate", request);
    invocation = request;
    Json inspect = Json::object();
    inspect.set("resource", invocation["resource"]);
    request = inspect;
    op = "inspect";
  }
  {
    Json in = Json::object();
    in.set("operation", op).set("request", request);
    library_call("resource.request.validate", in);
  }

  struct sigaction sa {};
  sa.sa_handler = on_interrupt;
  sigemptyset(&sa.sa_mask);
  struct sigaction previous {};
  g_interrupted = false;
  sigaction(SIGINT, &sa, &previous);
  struct Restore {
    struct sigaction prev;
    ~Restore() { sigaction(SIGINT, &prev, nullptr); }
  } restore{previous};

  PackageWriterLock lock(store_.home());
  const Installed provider = store_.load(id);
  const Json descriptor = descriptor_of(provider.manifest);
  const Json& identity = descriptor["identity"];
  if (!offers(descriptor, op)) throw std::runtime_error("provider " + id + " does not offer " + op);
  if (op == "inspect" && !same_identity(request["resource"]["provider"], identity)) {
    throw std::runtime_error("resource provider identity does not match selected package");
  }
  // Providers other processes serve are reachable only through an explicit grant.
  const std::string ledger = ledger_path(store_.home());
  std::vector<Peer> peers;
  if (!grants.empty()) {
    for (const Peer& peer : live_peers(ledger, &g_interrupted)) {
      const Json& peer_descriptor = peer.descriptor();
      for (const Json& grant : grants) {
        if (same_identity(grant["provider"], peer_descriptor["identity"]) && offers_operation(peer_descriptor, grant["contract"], grant["operation"].str())) {
          peers.push_back(peer);
          break;
        }
      }
    }
  }
  check_invocation(store_, id, peers);

  GraphOptions options;
  options.root_id = id;
  options.contract = resource_ref();
  options.ledger_path = ledger;
  options.peers = peers;
  options.cancel = &g_interrupted;
  options.timeout_ms = kTimeoutMs;
  options.review = [&](const Json& manifest) -> std::string {
    Installed p;
    p.manifest = manifest;
    if (!trust_.trusted_in(store_, p, kCommandScope)) {
      throw std::runtime_error("required package " + p.name() + " is not approved");
    }
    return store_.digest(p.name());
  };
  options.authorize = [&](const Json&, const Json& provider, const Json& request) {
    // Only a reverse call scoped to an active forward call may spend a grant.
    if (request["parent"].str().empty()) return false;
    for (const Json& grant : grants) {
      if (same_identity(grant["provider"], provider) &&
          grant["contract"]["name"].str() == request["contract"]["name"].str() &&
          grant["contract"]["version"].str() == request["contract"]["version"].str() &&
          grant["operation"].str() == request["operation"].str()) {
        return true;
      }
    }
    return false;
  };
  std::unique_ptr<ExecutionGraph> owned;
  try {
    owned = ExecutionGraph::open(store_, options);
  } catch (const std::exception&) {
    if (g_interrupted) throw std::runtime_error("context canceled");
    throw;
  }
  ExecutionGraph& execution = *owned;
  Object& graph = execution.root();
  std::atomic<bool> finished{false};
  std::thread watcher([&] {
    while (!finished) {
      if (g_interrupted) {
        execution.close();
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  });
  struct Done {
    std::atomic<bool>& finished;
    std::thread& t;
    ExecutionGraph& graph;
    ~Done() {
      finished = true;
      if (t.joinable()) t.join();
      graph.close();
    }
  } done{finished, watcher, execution};

  auto call = [&](const Json& contract, const std::string& operation, const Json& payload) {
    Json call_body = Json::object();
    call_body.set("contract", contract).set("operation", operation).set("payload", payload);
    Json input = Json::object();
    input.set("call", call_body).set("timeout_ms", kTimeoutMs);
    try {
      return graph.call("call", input);
    } catch (const std::exception&) {
      if (g_interrupted) throw std::runtime_error("context canceled");
      throw;
    }
  };

  try {
    Json envelope = call(resource_ref(), op, request);
    if (envelope.find("error") && !envelope["error"].is_null()) {
      try {
        Json in = Json::object();
        in.set("operation", op).set("request", request).set("error", envelope["error"]);
        library_call("resource.error.validate", in);
      } catch (const std::exception& e) {
        throw std::runtime_error(std::string("invalid resource error: ") + e.what());
      }
      throw std::runtime_error(remote_error(envelope["error"]));
    }
    const Json response = envelope["payload"];
    {
      Json in = Json::object();
      in.set("operation", op).set("provider", identity).set("request", request).set("response", response);
      library_call("resource.response.validate", in);
    }
    if (!is_call) {
      if (g_interrupted) throw std::runtime_error("context canceled");
      return response;
    }

    // The user explicitly requested this exact operation. The resource reference
    // travels in the payload so providers can enforce their domain authority; it
    // is not a grant. A contract used here must accept {resource, input}.
    Json need = Json::object();
    need.set("resource", invocation["resource"])
        .set("contract", invocation["contract"])
        .set("operation", invocation["operation"]);
    Json selection = Json::object();
    selection.set("descriptor", descriptor).set("inspection", response).set("requirement", need);
    Json payload = Json::object();
    payload.set("resource", invocation["resource"]).set("input", invocation["input"]);
    {
      Json in = Json::object();
      in.set("selection", selection).set("payload", payload);
      library_call("resource.call.validate", in);
    }
    Json result = call(invocation["contract"], invocation["operation"].str(), payload);
    // Errors of the domain operation, not discovery errors: the provider owns the mapping.
    if (result.find("error") && !result["error"].is_null()) throw std::runtime_error(remote_error(result["error"]));
    {
      Json in = Json::object();
      in.set("selection", selection).set("payload", result["payload"]);
      library_call("resource.result.validate", in);
    }
    if (g_interrupted) throw std::runtime_error("context canceled");
    return result["payload"];
  } catch (const std::exception&) {
    if (g_interrupted) throw std::runtime_error("context canceled");
    throw;
  }
}

}  // namespace ext

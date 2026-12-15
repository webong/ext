#include "serve.hpp"

#include <signal.h>

#include <atomic>
#include <chrono>
#include <map>
#include <ostream>
#include <regex>
#include <thread>

#include "execution.hpp"
#include "home.hpp"
#include "ledger.hpp"
#include "lock.hpp"
#include "peer.hpp"
#include "plan.hpp"

namespace ext {

namespace {

const char* const kUsage = "usage: ext package serve <installed-package-id> <contract>@<version>";

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

std::int64_t now_unix_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void serve_peer(const PackageStore& store, const Trust& trust, const std::string& id, const Json& contract, Streams& io) {
  if (!peers_supported()) throw std::runtime_error("unsupported plugin operation");
  const std::string home = store.home();
  std::optional<PackageWriterLock> lock;
  lock.emplace(home);
  check_invocation(store, id);
  const Installed manifest = store.load(id);

  std::map<std::string, std::string> reviewed;
  auto review = [&](const std::string& package) {
    Installed p = store.load(package);
    if (!trust.trusted_in(store, p, kCommandScope)) throw std::runtime_error("required package " + package + " is not approved");
    return store.digest(package);
  };
  GraphOptions options;
  options.root_id = id;
  options.contract = contract;
  options.ledger_path = ledger_path(home);
  options.cancel = &g_stop;
  options.review = [&](const Json& m) {
    const std::string digest = review(m["identity"]["id"].str());
    reviewed[m["identity"]["id"].str()] = digest;
    return digest;
  };
  std::unique_ptr<ExecutionGraph> graph = ExecutionGraph::open(store, options);
  // The graph owns reviewed copies after startup. Service lifetime must not hold the lock,
  // since another host can share this package home.
  lock.reset();

  const Json descriptor = descriptor_of(manifest.manifest);
  if (!graph->publication()) throw std::runtime_error("peer service requires a published, reviewed graph");
  const Json session = graph->session_of(descriptor["identity"], contract);
  if (!session.is_string()) throw std::runtime_error("no matching plugin");

  Json advertised = Json::object();
  advertised.set("apiVersion", descriptor["apiVersion"]).set("identity", descriptor["identity"]);
  Json contracts = Json::array();
  for (const Json& c : descriptor["contracts"].as_array()) {
    if (c["name"].str() == contract["name"].str() && c["version"].str() == contract["version"].str()) {
      contracts.push(c);
      break;
    }
  }
  advertised.set("contracts", contracts);

  PublishOptions publish;
  publish.ns = graph->publication()->ns();
  publish.session_id = session.str();
  publish.check_review = [&] {
    for (const auto& [package, approved] : reviewed) {
      if (review(package) != approved) throw std::runtime_error("reviewed package " + package + " changed");
    }
  };
  publish.before_renew = [&] { graph->root().call("observe"); };
  publish.invoke = [&](const Json& request, std::int64_t deadline) {
    Json call = Json::object();
    call.set("contract", request["contract"]).set("operation", request["operation"]).set("payload", request["payload"]);
    Json input = Json::object();
    const std::int64_t left = deadline > 0 ? deadline - now_unix_ms() : 5000;
    input.set("call", call).set("timeout_ms", std::max<std::int64_t>(left, 1));
    return graph->root().call("call", input);
  };
  const Directory directory(graph->publication()->path());
  std::unique_ptr<Publication> published = directory.publish(advertised, publish, &g_stop);
  io.out << "serving " << id << ' ' << contract["name"].str() << '@' << contract["version"].str() << '\n';
  io.out.flush();

  std::atomic<bool> finished{false};
  std::thread watcher([&] {
    while (!finished) {
      if (g_stop) {
        published->close();
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  });
  struct Done {
    std::atomic<bool>& finished;
    std::thread& t;
    ~Done() {
      finished = true;
      if (t.joinable()) t.join();
    }
  } done{finished, watcher};
  published->wait();
  // The watcher may be inside close(): it must be done with the publication before it goes.
  finished = true;
  if (watcher.joinable()) watcher.join();
  published.reset();
  graph->close();
}

}  // namespace

int run_package_serve(const PackageStore& store, const Trust& trust, const Args& args, Streams& io) {
  if (args.size() != 2) {
    io.err << kUsage << '\n';
    return 2;
  }
  const std::size_t at = args[1].find('@');
  const std::string name = at == std::string::npos ? args[1] : args[1].substr(0, at);
  const std::string version = at == std::string::npos ? "" : args[1].substr(at + 1);
  static const std::regex identifier("^[a-z0-9][a-z0-9._/-]{0,255}$");
  static const std::regex revision("^[A-Za-z0-9][A-Za-z0-9._:+/-]{0,255}$");
  if (!std::regex_match(name, identifier) || !std::regex_match(version, revision)) {
    io.err << "ext: package serve: invalid plugin contract: contract requires a name and exact version\n";
    return 2;
  }
  Json contract = Json::object();
  contract.set("name", name).set("version", version);

  struct sigaction sa {};
  sa.sa_handler = on_signal;
  sigemptyset(&sa.sa_mask);
  struct sigaction old_int {}, old_term {};
  g_stop = false;
  sigaction(SIGINT, &sa, &old_int);
  sigaction(SIGTERM, &sa, &old_term);
  struct Restore {
    struct sigaction i, t;
    ~Restore() {
      sigaction(SIGINT, &i, nullptr);
      sigaction(SIGTERM, &t, nullptr);
    }
  } restore{old_int, old_term};

  try {
    serve_peer(store, trust, args[0], contract, io);
  } catch (const std::exception& e) {
    io.err << "ext: package serve: " << e.what() << '\n';
    return 1;
  }
  return 0;
}

}  // namespace ext

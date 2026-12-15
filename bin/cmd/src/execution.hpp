// An execution graph: a root provider and everything it needs, planned, reviewed and started
// by the engine in processes it owns. The engine does the planning, the private copies and
// every process lifetime; this layer supplies approval (review of the bytes, authorization
// of reverse calls), providers served by other processes, and publication to the ledger.
#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine.hpp"
#include "package.hpp"
#include "peer.hpp"
#include "publication.hpp"

namespace ext {

struct GraphOptions {
  std::string root_id;
  Json contract;  // {name, version} of the root call
  // Where the graph is observed from other processes; empty publishes nothing.
  std::string ledger_path;
  // Live providers other processes serve. An installed package of the same id has precedence.
  std::vector<Peer> peers;
  // The approved digest of an installed package's bytes; throws when it is not approved.
  std::function<std::string(const Json& manifest)> review;
  // Whether a reverse call may proceed. Absent denies every one.
  std::function<bool(const Json& consumer, const Json& provider, const Json& request)> authorize;
  // Ends the wait for startup early.
  const std::atomic<bool>* cancel = nullptr;
  int timeout_ms = 5000;
};

class ExecutionGraph {
 public:
  // Opens, plans, reviews, starts and (when asked) publishes. Throws with the graph closed.
  static std::unique_ptr<ExecutionGraph> open(const PackageStore& store, const GraphOptions& options);
  ~ExecutionGraph();

  Object& root() { return *root_; }
  // The graph's own session of contract, for serving it to peers.
  Json session_of(const Json& identity, const Json& contract);
  const GraphPublication* publication() const { return publication_.get(); }
  // Closes the whole graph and then marks its ledger observation closed. Safe to call twice and
  // from another thread; returns once the first call finished.
  void close();

 private:
  ExecutionGraph() = default;
  std::unique_ptr<Object> root_;
  std::unique_ptr<EventPump> pump_;
  std::unique_ptr<GraphPublication> publication_;
  std::mutex mu_;
  bool closed_ = false;
  std::string close_error_;
  // The peers by identity, for the callbacks the graph asks for.
  std::map<std::string, Peer> external_;
  std::unique_ptr<Directory> directory_;
  GraphOptions options_;
};

}  // namespace ext

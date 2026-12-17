// Publishing a running execution graph to the ledger so other ext processes can observe it.
// Every invocation owns a new namespace; a later process never clears another owner's
// observations, even after a crash. These are observations, not leases, and grant nothing.
#pragma once

#include <map>
#include <memory>
#include <string>

#include "engine.hpp"
#include "ledger.hpp"
#include "peer.hpp"

namespace ext {

class GraphPublication {
 public:
  // peers are the externally served providers of the graph, by their canonical identity text.
  static std::unique_ptr<GraphPublication> publish(Object& graph, const std::string& ledger_path,
                                                   const std::map<std::string, Peer>& peers);
  // Marks the owner closed. Only after the graph shut down cleanly.
  void finish();

  const std::string& ns() const { return ns_; }
  const std::string& path() const { return path_; }

 private:
  GraphPublication(LedgerObject store) : store_(std::move(store)) {}
  LedgerObject store_;
  std::string ns_;
  std::string path_;
  std::int64_t revision_ = 0;
  Json owner_;
};

// The identity as a map key: id, revision and version.
std::string identity_key(const Json& identity);

}  // namespace ext

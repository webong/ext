// "ext resource": offline discovery of installed resource providers and, on explicit
// request, a bounded live list/inspect/call through the execution graph. Listing a
// declaration grants no authority to launch or reach the provider; launching needs
// the package approved, and the provider enforces its own resource policy.
//
// Not here: live peers (providers another process advertises in the ledger). A
// --allow-dependency grant applies to installed providers only.
#pragma once

#include <string>

#include "command.hpp"
#include "package.hpp"

namespace ext {

class ResourceManager {
 public:
  ResourceManager(PackageStore store, Trust trust) : store_(std::move(store)), trust_(std::move(trust)) {}
  // args are the arguments after "resource".
  int run(const Args& args, Streams& io);

 private:
  Json providers() const;
  Json invoke(const std::string& op, const std::string& id, const std::string& request,
              const std::vector<Json>& grants) const;

  PackageStore store_;
  Trust trust_;
};

}  // namespace ext

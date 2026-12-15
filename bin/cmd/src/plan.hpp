// Dependency planning over the installed packages, done by the engine: which
// provider serves each requirement, and which of them this host has approved.
#pragma once

#include <string>

#include "package.hpp"
#include "peer.hpp"

namespace ext {

// The runtime descriptor of a manifest: identity, contracts and reverse calls.
Json descriptor_of(const Json& manifest);

// The report "ext package plan" prints: {status, plan, issues, unapproved, previous?}.
// without names an installed package to leave out; with names a sealed package
// directory to consider in its place. Throws for a failure that is not a plan status.
// peers are live registrations of providers served by other processes: each stands in for a
// package with its descriptor alone, and an installed package of the same id has precedence.
Json resolve_plan(const PackageStore& store, const std::string& without = "", const std::string& with = "",
                  const std::vector<Peer>& peers = {});

// Fails unless the packages id needs resolve and are all approved, so a revoked
// provider cannot be used through an approved consumer. Throws std::runtime_error.
void check_invocation(const PackageStore& store, const std::string& id, const std::vector<Peer>& peers = {});

// Fails when replacing the installed package with the sealed one in dir would leave
// installed consumers without a provider. A package that is not yet installed is fine.
void check_replacement(const PackageStore& store, const std::string& dir);

// Fails when removing id would leave installed consumers without a provider.
void check_removal(const PackageStore& store, const std::string& id);

// Fails when installed consumers have requirements and the plan does not resolve.
void check_requirements(const PackageStore& store);

}  // namespace ext

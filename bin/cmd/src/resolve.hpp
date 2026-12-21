// `ext package claims` and `ext package resolve`: run trusted claiming adapters against the
// recorded inventory, read capability claims, resolve requirements with live binding verification,
// and optionally execute one child command with those bindings in its environment only.
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

extern const char* const kClaimsUsage;
extern const char* const kResolveUsage;

int run_package_claims(const PackageStore& store, const Trust& trust, const Args& args, Streams& io);
int run_package_resolve(const PackageStore& store, const Args& args, Streams& io);

}  // namespace ext

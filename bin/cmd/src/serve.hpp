// "ext package serve <installed-package-id> <contract>@<version>": runs an installed, approved
// package in an execution graph of its own and advertises one of its contracts to other ext
// processes of the same user through the ledger, until interrupted.
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

int run_package_serve(const PackageStore& store, const Trust& trust, const Args& args, Streams& io);

}  // namespace ext

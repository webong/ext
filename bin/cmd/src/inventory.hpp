// "ext package inventory": what each installer adapter has put on this machine, read from the
// ledger, and "ext package inventory scan", which asks each trusted installer adapter for its
// `inventory` and records the answer.
//
// ext chooses nothing about the records: the ledger's C functions validate a report, key its
// records and plan the namespace it leaves behind (a complete scope is replaced, a partial or
// failed one only adds or keeps), and this layer runs the adapters, commits the plan and shows the
// result. The scan never changes a record after a failed or unsupported run, and the view never
// runs an adapter.
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

// args are the arguments after "inventory".
int run_package_inventory(const PackageStore& store, const Trust& trust, const Args& args, Streams& io);

// Usage line, for the package command's help.
extern const char* const kInventoryUsage;

}  // namespace ext

// "ext package graph migrate": moves a ledger's live package graph records to the namespace
// the engine currently projects. The engine names the schema; the ledger moves the records.
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

int run_package_graph(const PackageStore& packages, const Trust& trust, const Args& args, Streams& io);

}  // namespace ext

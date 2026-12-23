// "ext package govern ...": consumer bindings, reconciliation-based drift
// detection, and unified cross-manager audit (trust, elevation grants,
// ext.privilege history, and binding drift). Verb 3 of ADR #231.
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

int run_package_govern(const PackageStore& store, const Trust& trust, const Args& args, Streams& io);

}  // namespace ext

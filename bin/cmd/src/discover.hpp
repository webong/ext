// Registers the commands installed packages declare.
#pragma once

#include <memory>
#include <string>

#include "package.hpp"
#include "registry.hpp"

namespace ext {

// Registers the commands of every installed, verified, trusted package as
// package-sourced entries. Anything it skips is a note on the registry, never
// silent: an untrusted package, an invalid declaration, a name that cannot be registered.
void discover(Registry& reg, std::shared_ptr<const PackageStore> store, std::shared_ptr<const Trust> trust);

// Registers verified packages installed beside the executable (root, normally
// ext-packages). They are part of the same release and trust boundary as ext
// itself; packages in the ext home still need an explicit "ext package trust".
void discover_bundled(Registry& reg, const std::string& root);

}  // namespace ext

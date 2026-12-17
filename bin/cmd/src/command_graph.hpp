// Runs one command a trusted package declares, as a guest on the engine's
// execution graph: review of the reachable packages, private snapshots, process
// supervision and authenticated transport are the engine's; this chooses the
// policy (who is approved, what a guest inherits) and presents the output.
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

struct CommandContext {
  const PackageStore* store = nullptr;
  // Null for packages shipped beside the executable, which are part of the same
  // release trust boundary as ext itself.
  const Trust* trust = nullptr;
  // True to require the package's dependencies to resolve and be approved at launch.
  bool check_plan = false;
};

int run_package_command(const CommandContext& ctx, const Installed& installed, const Declared& declared,
                        const Args& args, Streams& io);

// The descriptors "--flag N" selects from args among the declared flags: only
// numbers 3..64, and none on Windows. Throws std::runtime_error.
std::vector<int> command_fds(const Args& args, const std::vector<std::string>& flags);

}  // namespace ext

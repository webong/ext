// The ext command: runs the command named by its first argument through the
// registry and answers questions about the registry itself.
#pragma once

#include <functional>
#include <string>

#include "command.hpp"
#include "registry.hpp"

namespace ext {

// The version of ext itself; the build sets it (-DEXT_VERSION=...).
#ifndef EXT_VERSION
#define EXT_VERSION "0.1.0-dev"
#endif
inline const char* version() { return EXT_VERSION; }

struct Options {
  Registry* registry = nullptr;
  // Runs "ext package ...", given the arguments after "package". Empty means the
  // host has no package management.
  RunFn package;
};

// Executes ext with args (without the program name) and returns the exit code.
int run(const Options& options, const Args& args, Streams& io);

}  // namespace ext

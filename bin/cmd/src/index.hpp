// "ext package index <output> <archive>...": a registry index over sealed package archives.
#pragma once

#include "command.hpp"

namespace ext {

// Writes the index and prints its digest. Every archive is installed into a scratch store to
// verify it, and must sit beside the index with a URL-safe name.
int run_package_index(const Args& args, Streams& io);

}  // namespace ext

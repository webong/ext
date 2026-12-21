// "ext bundle fetch|bind": bringing a C library into a Go project before it builds.
// fetch reads the library's citation, downloads and verifies each target's published
// build and lays out a Go package the project imports; bind generates a typed Go
// binding from the description of the library's interface. Where they write, and what,
// comes from the flags, then EXT_GO_DIR, then ext-go.json in the module root, then the
// defaults (internal/extlib/<library> in the module).
#pragma once

#include "command.hpp"
#include "download.hpp"

namespace ext {

inline constexpr const char* kLibraryUsage =
    "usage: ext bundle fetch -lib <name> [-citation file] [-driver cgo,c2go,purego] [-target goos/goarch,...] [-dir dir] "
    "[-package name] [-offline]\n"
    "       ext bundle bind -lib <name> [-description file] [-dir dir] [-package name]";

// args are the arguments after "bundle" and begin with "fetch", "bind" or "help".
int run_library_command(const Args& args, Streams& io, const DownloadOptions& downloads);

}  // namespace ext

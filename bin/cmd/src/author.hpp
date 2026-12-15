// "ext package pack | build | test | doctor": authoring. A package is sealed from a source
// directory for one target: declared artifacts only are copied, hashed and pinned in the
// manifest, an immutable revision is filled in, and the engine verifies the result. Nothing
// is installed or trusted. Digests, validation and verification are the engine's.
//
//   pack <dir> --output <zip> [--manifest p] [--os o] [--arch a]   seal a directory into a new zip
//   pack --descriptor d --protocol p --binary b --output <dir> ...   seal one executable into a directory
//   build <dir> --output <zip> ... -- <command>...                   run a command in a copy, then pack
//   test <dir> ...                                                   check a package without writing it
//   doctor <installed-id>                                            check an installed package
#pragma once

#include "command.hpp"
#include "package.hpp"

namespace ext {

class Author {
 public:
  Author(const PackageStore& store, const Trust& trust) : store_(store), trust_(trust) {}
  // sub is one of pack, build, test, doctor; args are the arguments after it.
  int run(const std::string& sub, const Args& args, Streams& io) const;

 private:
  const PackageStore& store_;
  const Trust& trust_;
};

}  // namespace ext

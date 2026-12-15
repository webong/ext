// Launchers: executable files a package declares in the metadata key "ext.launcher/v1".
// Trusting the package copies each beside ext, so a name on PATH reaches the package's
// own program; removing or untrusting it takes them away again. The files are artifacts
// of the sealed package, so their digests are part of what the user approved. ext knows
// nothing about what a launcher runs.
#pragma once

#include <string>
#include <vector>

#include "package.hpp"

namespace ext {

inline constexpr const char* kLauncherScope = "ext.launcher/v1";
inline constexpr const char* kLauncherLedger = ".package-launchers.json";

struct Launcher {
  std::string name;
  std::string file;    // the file name installed beside ext
  std::string source;  // the artifact's path inside the installed package
};

// The directory launchers are installed in: EXT_BIN_DIR, else the directory of ext.
std::string launcher_directory();

// The launchers this package declares for this platform. A package without the
// metadata key declares none. Throws DeclareError for an invalid declaration.
std::vector<Launcher> declared_launchers(const Installed& p);

// Copies the package's launchers into the launcher directory and records them in the
// ledger under home. A file that exists and is not a launcher this package installed
// is never replaced. Returns the file names installed.
std::vector<std::string> install_launchers(const std::string& home, const Installed& p);

// Deletes the launchers recorded for the package whose contents are still as ext
// wrote them, and forgets the rest. Returns the file names removed.
std::vector<std::string> remove_launchers(const std::string& home, const std::string& id);

}  // namespace ext

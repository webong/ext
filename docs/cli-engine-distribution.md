# Canonical engine in CLI distributions

Every CLI archive carries `bin/ext-lib/` with the engine's three C libraries built from the
same commit: the plugin library with `interface.json`, the ledger with `ledger-interface.json` and
Agenda with `agenda-interface.json`, and an `engine.json` record of all three. `ext` hands the
ledger and Agenda to the programs it starts as `EXT_LEDGER_LIBRARY` and `EXT_AGENDA_LIBRARY`
(CTX runs its approved actions on Agenda). Ext loads this copy through the
public described library interface. No C compiler or environment override is
needed to use source catalogs and dependency planning from an installed release.

The release catalog builds native engines on Linux amd64/arm64, macOS universal,
and Windows amd64/arm64 from the same checkout as the CLI. These jobs reuse the
existing native engine build and test script. `stage-cli-engine.py` copies the
actual library bytes, records their SHA-256, target, Git revision and interface
digest, and rejects inconsistent inputs before CLI archive assembly. No new
third-party library or downloaded unpinned engine is introduced.

The same native jobs build `ext` itself (`bin/cmd`, C++) for their platform and stage it beside the engine
(`<native>/<os>/<arch>/ext`, `ext.exe` on Windows); the macOS job builds one universal binary for both
darwin targets. There is no cross-compilation and no Go `ext`. `build-release-ext.sh` copies that binary
into each archive beside its engine and nothing else: the archive carries no product (2026-12-24;
ctx, ctn and cto are programs of their own, each installed as an Ext package with `scripts/install-product.sh`).
A release's native job configures `ext` with `EXT_CLI_REQUIRE_HTTPS`, so a missing libcurl fails the build
(vcpkg's static libcurl on Windows) instead of producing an `ext` that refuses remote archives.

`build-release-ext.sh` requires all six CLI targets by default, before compiling
or emitting archives. The release prepare job explicitly clears any target
subset override. A missing native job or artifact therefore fails preparation.
For local rehearsals, `EXT_RELEASE_TARGETS` may name a subset and
`EXT_RELEASE_NATIVE_DIR` may point to staged native artifacts. These overrides
publish nothing and are not a way to pass the full release gate.

Both installers require a bundled engine and run an empty package plan from the
staged executable in a temporary home before copying it. Existing package stores
are not used for this check. Source installation requires CMake and
a native C compiler, builds `ext` and the canonical library, and carries it in the same
layout. Root README installation instructions remain focused on the installer.

The macOS native archive and file-based installer path have been exercised
locally. Linux and Windows builds are configured in the native release matrix;
their platform execution remains CI evidence to collect before a release.

# Cross-platform support

ctx uses a native Go core on macOS, Linux, and Windows. Tool-specific behavior
lives in adapter packages, with POSIX implementations for macOS and Linux and
PowerShell implementations where Windows needs them.

## Supported capabilities

- The [project file](ctx-project-file.md) (`ctx.toml`, with `[env]`), central project map, fallback, and named-profile resolution.
- `ctx status`, `ctx resolve`, `ctx explain`, and `ctx version`.
- Profile environment application through `ctx env`, `ctx run --`, and `ctx shell`.
- Provider-driven Docker, Podman, nerdctl/containerd, and Apple Container
  selection through `ctx run`.
- Manager-app adapters for Rancher Desktop, OrbStack (macOS), and Docker
  Desktop, with read-only diagnostics and explicit CLI-backed start/stop.
- Native compilation on macOS, Linux, and Windows.
- Windows `.cmd` engine shims and a PowerShell source installer.
- Adapter API v2.0 discovery, checksum trust, lifecycle commands, and process dispatch.
- Runtime-independent `supports` declarations for resource kinds such as
  virtualizers and containers, projected into the system graph.
- Platform-specific `.ctxadapter` archives and checksum-pinned indexes, so `ext`
  can install compiled adapters without a Go toolchain.
- Computer-runtime adapters for Kubernetes, cloud CLIs, and databases.
- Browser-provider aggregation, validation, launching, and diagnostics.
- Atomic, lock-protected `set`, `clear`, and profile configuration mutations.
- Registry-backed build caches plus image and named-volume transfers across
  Docker, Podman, nerdctl/containerd, and Apple Container endpoints.
- Windows-native PowerShell providers for the optional browser, Kubernetes, cloud,
  PostgreSQL, and MySQL adapters.
- Checksum-verified macOS, Linux, and Windows `ext` release archives, GitHub
  build provenance attestations, and source installers for each platform
  (adapters ship separately from the [adapter repositories](adapter-repositories.md)).
- Explicit `EXT_SHELL`/`--shell` selection and dynamic PowerShell completion for
  commands, adapters, profiles, selectors, and discovered context values.
- Adapters as Ext packages: the installer installs `ext` alone, and `ext source` and
  `ext package` install and trust adapters explicitly.

Build and install `ext` locally (installs `ext` and the engine's C libraries alone):

~~~sh
./install.sh
ext version
~~~

Install the standalone product programs (`ctx`, `ctn`, `cto`) from a source checkout. Each is
installed as an Ext package, and trusting the package places its program beside `ext`
(`--program`, or `-Program` on Windows, copies the program alone, with no package):

~~~sh
./scripts/install-product.sh
ext package trust ext/ctx
ctx version
~~~

On Windows, from a source checkout:

~~~powershell
.\install.ps1
ext.exe version
.\scripts\install-product.ps1
ext.exe package trust ext/ctx
ctx.exe version
~~~

## Architecture

The architecture separates three runtimes—`computer`, `manager`, and
`browser`—from two interaction surfaces: `shell` and `web`. Individual
applications are maintained or external providers, so operating-system support
and CLI-specific behavior live in adapter packages rather than accumulating
platform or engine switches in the core. Providers are discovered from their
API v2.0 `runtime`, `surfaces`, and `capabilities`; adding one does not require
recompiling ctx.

# c2goengine

The C libraries of `lib/`, translated to Go by [ccgo](https://pkg.go.dev/modernc.org/ccgo/v4) and
linked into your program: no cgo, no C compiler, the same answers as the C library. One package each;
the module has no root package.

`c2goengine/pledge` is lib/pledge's. On 64-bit Linux and macOS it is the **c2go driver** of the
engine's library interface (`ext_pledge_open`, `_call`, `_close`): importing it registers the driver,
and the engine's one Go API, [`cengine/pledge`](../cengine/pledge), runs on it, as it runs on the cgo
driver or on purego:

```go
import (
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	_ "github.com/webong/ext/pkg/ext-go/c2goengine/pledge" // the c2go driver (-tags ext_c2go)
)

lib, err := pledge.Default() // chooses c2go over purego unless EXT_ENGINE names another
session, err := lib.OpenProcess(ctx, descriptor, pledge.Launch{Executable: path}, options)
```

`pledge.Bind()` names the driver explicitly. On every platform with a translation, Windows included,
`EngineCall` runs the engine's pure services (descriptor, request, response, frame, manifest, schema
and endpoint rules; see [lib/pledge/services.md](../../../lib/pledge/services.md)) on bounded JSON.

`TestTranslatedDriver` holds `cengine/pledge` over the translation to the checks every driver passes
(`cengine/pledge/pledgetest`: sessions, observer events, engine-started processes, the registry,
`RunPackage`), and `TestEngineChecks` runs every check of `engine/plugin/plugintest/enginetest` that
needs only `EngineCall`; the module's own tests add concurrency, memory and platform-table checks.
The translation is about twice as slow as the native library.

## Platforms

The translation is generated for a platform on that platform (ccgo reads the platform's headers),
so there is one file per target. POSIX platforms translate the whole engine (the services, the
host and the library interface with its store, registry, execution graph and the rest); Windows
translates the services only, because the host's filesystem and random-number
code there is Win32. The platforms are darwin/arm64, darwin/amd64, linux/arm64, linux/amd64,
windows/amd64 and windows/arm64.

The translation is not committed. This module holds the generator (`tools`) and the hand-written
binding beside the translation (`pledge/internal/ccgo`), which builds only with `-tags ext_c2go`, once a
translation is there; without it `Available` is false, `EngineCall` returns `pledge.ErrUnsupported`
and `Bind` reports the driver unavailable.

## Getting the translation

A project fetches it from the ext-pledge release, which translates and tests every platform and
publishes each as the c2go driver's archive:

```sh
ext bundle fetch -lib ext_pledge -driver c2go   # internal/extlib/pledge: the translation and its binding
```

The package it writes is the translation with its driver (`Driver`, `Call`), named for the project,
with each file named for its platform and no build tag needed. Importing it registers the c2go driver,
so `cengine/pledge.Default` runs on it.

## Generating it here

```sh
cd pkg/ext-go/c2goengine/tools
GOWORK=off go run .                     # pledge/internal/ccgo/generated_<goos>_<goarch>.go, not committed
cd .. && go test -tags ext_c2go ./...    # the translation as a driver, held to the shared checks
```

or `scripts/c2goengine-translate.sh`, which does both (and, given a version, stages the release's
archive: the generator's `-publish dir` writes the files of the package that build for the platform,
each named for it). The generator needs Go 1.26 or newer (ccgo's floor), a C compiler on the path for
the preprocessor, and `gofmt`. It copies `lib/pledge`'s `core_sources` from `CMakeLists.txt`,
including the shared yyjson and SHA-256 sources under `util`, into a temporary directory. It
applies the few edits ccgo needs (listed in `tools/generate/plugin.go`, each checked
to match exactly once, none to the repository's files), and runs ccgo there with relative paths, so
the output is the same bytes wherever it runs. Each generated file names a digest of what it was made
from (the sources and every header without their comments, the flags, and the ccgo and libc
versions). The `c2goengine` workflow translates and tests every supported platform on each change.

`libc` is pinned in three places that must agree: `libcVersion` in `tools/generate/shared.go`, `tools/go.mod`
and this module's `go.mod`. The generator refuses to run when they differ.

## Windows

Both Windows platforms translate the services, not the host: `Available` is true and `EngineCall`
answers, while there is no driver of the library interface, so `Bind` reports it unavailable and
`cengine/pledge` uses another driver. The host's filesystem and random-number code is Win32 (`fs_win32.c`,
`random_win32.c`) and its channel to a child process needs the Windows API; translating them is the
same work again.

The generator runs in an MSYS2 shell for the compiler's headers (MinGW-w64 gcc for amd64, clang on
arm64 where gcc has no port), which the workflow sets up. Three things stood in the way, all in the
generator's shims and none in the C:

- MinGW's `_mingw.h` declares `__int128` itself when the compiler's `__SIZEOF_INT128__` is missing,
  and ccgo cannot type-check that declaration; on Windows the macro stays defined (the engine never
  uses the type).
- ccgo's Windows libc has no `__fpclassify`, which `fpclassify` expands to, and no `clock_gettime64`,
  which winpthreads' inline `clock_gettime` calls. `tools/generate/shim/windows.c` defines both, once: the
  wall clock from `_ftime64` (millisecond resolution), the monotonic clock from the performance
  counter.
- The shim is a source of its own and not part of the force-included header, because every
  translation unit includes the header and the definitions would be repeated.

## What the translation needed

ccgo translates C to Go over a Go reimplementation of libc. Getting this engine through it took
changes in the generator and none in the C:

- yyjson, the JSON library: its own switches for no 128-bit integers, no alignment or inline
  attributes, and no GCC inline assembly (edits to the copy of `yyjson.h` and `yyjson.c`, each
  checked to match exactly once).
- `<stdatomic.h>`: ccgo does not translate the `__c11_atomic` builtins, so a stand-in over the GCC
  ones it does translate.
- Condition variables (`tools/generate/shim/compat.h`, `missing.c`): ccgo's libc does not implement
  condition-variable attributes, and takes timed-wait deadlines on the real-time clock where the
  engine's are on the monotonic one, so a wait that takes either replaces `pthread_cond_timedwait`.
  macOS's relative timed wait and the attribute functions are defined the same way.
- The channel to a child process (`channel.h`): written in Go over `os/exec`
  (`pledge/internal/ccgo/channel.go`) in place of `channel_posix.c`, which needs `socketpair` and
  `posix_spawn`, absent from ccgo's libc. The C calls it through a table the Go code installs. It owns
  the child's pipes and reaps it in a goroutine, so `ext_channel_exit_code` reports the shell exit
  status as `channel_posix.c` does, and `ext_channel_close_input` ends the child's input once what
  was queued is written.
- The library interface (2026-12-17): its description (`interface.json`) is written as C as CMake
  does; `strtok_r`, `mkdtemp` and `getpeereid` (which refuses, so the translation serves no peers)
  are defined in `missing.c`, and on macOS `dirfd` and the `fcntl` duplications
  (`F_DUPFD_CLOEXEC`) that ccgo's darwin libc lacks; miniz's inflate decoder is a coroutine whose
  cases sit inside loops, which ccgo turns into gotos into blocks that Go refuses, so `archive.c`
  gets a decoder that refuses (`tinfl_none.c`): the translated store installs plain tar archives,
  not zip or gzip.

Every byte slice that crosses is copied into memory the translated code owns: it does pointer
arithmetic on what it is given, including the address one past the end, which a Go allocation does not
allow (the race detector's pointer checks stop the program).

The vet diagnostics ccgo's output attracts (unreachable code, `unsafe.Pointer` conversions) are not
ours to fix, so `scripts/check-standalone-modules.sh` and `scripts/release-standalone.sh` vet every
package of the module except `pledge/internal/ccgo`.

## Not here yet

- Zip and gzip-compressed archive installs (see above), and peers.
- The library interface on Windows (see above).
- The socket backend: the Go channel runs child processes only, so a host over a connected socket is
  `unsupported`.
- The engine's instance and stream managers have no Go binding on any driver.

## Ledger driver

`ledger.Bind()` uses the translated `lib/ledger` portable profile. Its private ABI
driver and generated translation live in `ledger/internal/ccgo`; the public
`ledger` package and its `Bind()` API are unchanged. Generate it
with `go run . -library ledger` in `tools`, then build with
`-tags ext_ledger_c2go`. `-publish <directory>` stages the translation and driver
without build tags, for a fetched package. Nothing is published by this command.

The source list is `ledger_portable_sources` in the C library's CMake file.
Memory/file storage, watches, validation, transaction fingerprints and recorder
projections execute translated C. Native collection and process supervision
return `unsupported`; Windows and non-64-bit translation return an unavailable
driver error. The current supported targets are Linux/macOS on amd64/arm64.

`bash scripts/ledger-c2go.sh` builds and tests the native portable profile,
regenerates the translation, and requires all translated ledger checks to run.
The c2go CI cells run it on their supported POSIX targets.

## Driver and backend boundaries

This module implements translated-C drivers and bindings, retaining its existing
build tags, supported-target checks and unavailable behavior. It does not own
Yaegi, WASM or HashiCorp guest execution; those are independent plugin backends
at their existing module paths. Shared plugin definitions live in `engine/plugin`.

The generator also accepts `-out-dir`, custom JSON recipes (`-recipe`), and
existing Go translation packages (`-translations`). See the [generator guide](tools/README.md)
for precedence, external-library examples, and runtime requirements. Built-in
plugin and ledger defaults are unchanged.

Build-time Go programs can call `tools/generate.Generate(ctx, Config)` directly.
It accepts typed recipes and explicit source/output locations; the existing
generator command delegates to that API. The tools module remains separate from
the runtime SDK.

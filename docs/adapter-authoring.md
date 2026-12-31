# Build an ext adapter

An ext adapter is a separate process that implements its declared Ext contract.
It can be written in Go, a shell language, or another language. A ready-to-run
adapter needs a manifest, an executable for the target OS, and any runtime
assets or dependencies that executable uses. This guide's command examples use
the `ext.adapter/2.0` tool contract; a provider such as `xallet.app/tab/coreml` uses
`ext.intelligence.tensor/v1` and is still a sealed Ext package.

Use `ext` as the main installation entry point. The commands below use
`ext package`. CTX and CTN consume installed adapters and do not manage them;
CTN can consume installed adapters without running CTX; `ctn adapter ls` is read-only.

Adapters belong to Ext, not to the interface that invokes them. CTX and CTN
consume the declared capabilities they understand and permit, provided the
adapter is installed, trusted, and available in their configured home. One
adapter can serve both products. See [adapter management](adr-adapter-management.md).

Adapters live outside ext. The ones maintained alongside it are in the
[adapter repositories](adapter-repositories.md) and make working examples of
every contract below.

## Required pieces

| Piece | What an author supplies |
| --- | --- |
| `ext.json` | The ext package manifest: unique name, the `ext.adapter` contract with the capabilities you implement, the executable as an artifact, and a `ext.adapter/v1` metadata object with runtime, surfaces and the rest (see [the manifest](adapter-api.md#manifest)). |
| Executable | Handlers for `validate`, `doctor`, and at least one of `run`, `open`, or `share`. Add `list` to discover selections. |
| Native integration | Product-specific discovery, selection validation, command routing, protocols, paths, and diagnostics. |
| Runtime dependencies | A native tool, script interpreter, or runtime assets where required. Document these requirements and diagnose missing dependencies; installation does not provision them. |
| Distribution package | A ready directory or one `.ctxadapter` archive per OS/architecture. A platform index is optional. |

For Go source builds, also supply a Go `main` package and its own `go.mod`.
Depend on published module versions and verify with `GOWORK=off`; a workspace
build can hide missing or unpublished dependencies. Other languages likewise
use published, pinned dependencies instead of relative paths into this
repository. Users installing prebuilt packages do not need the adapter's
build toolchain.

Product-specific behavior belongs in the adapter. Ext libraries handle generic
contracts, validation, package trust, and invocation; a product handles its own
selection and command dispatch. Related adapters can reuse an engine
owned by their family adapter, with each product supplying its own configuration.
See [architecture and ownership](adapter-api.md#architecture-and-ownership).

## 1. Choose the runtime and operations

| Runtime | Typical integration | Surface |
| --- | --- | --- |
| `computer` | Host CLI, cloud profile, database client, interpreter, or application | `shell` for commands; `web` for opening URLs |
| `manager` | Container/workload engine or desktop manager | Usually `shell` |
| `browser` | Browser profiles, resources, and page workflows | `web` for URL opening; add `shell` if implementing `run` |

Declare only operations the executable implements. `run` requires `shell`;
`open` requires `web`. Both surfaces can be declared. Capabilities describe
operations; `supports` describes resource kinds and does not implement an
operation by itself.

## 2. Write the manifest

An adapter's manifest is `ext.json`, an ext package document. A small
selectable Go CLI adapter can start with:

```json
{
  "apiVersion": "ext.io/v1",
  "artifacts": [
    {
      "name": "main",
      "path": "ctx-my-tool",
      "sha256": ""
    },
    {
      "name": "main-windows",
      "path": "ctx-my-tool.exe",
      "sha256": "",
      "os": "windows"
    }
  ],
  "entrypoints": [
    {
      "name": "main",
      "runtime": "argv",
      "artifact": "main",
      "protocols": [
        "ext.adapter/2.0"
      ]
    },
    {
      "name": "main.windows",
      "runtime": "argv",
      "artifact": "main-windows",
      "protocols": [
        "ext.adapter/2.0"
      ]
    }
  ],
  "metadata": {
    "ext.adapter/v1": {
      "description": "Route my tool through a project-selected context",
      "runtime": "computer",
      "surfaces": [
        "shell"
      ],
      "selector_key": "my_tool",
      "commands": [
        "my_tool"
      ],
      "go_entry": "."
    }
  },
  "kind": "package",
  "identity": {
    "id": "my_tool",
    "revision": ""
  },
  "contracts": [
    {
      "name": "ext.adapter",
      "version": "2.0",
      "operations": [
        {
          "name": "list"
        },
        {
          "name": "validate"
        },
        {
          "name": "run"
        },
        {
          "name": "doctor"
        }
      ]
    }
  ]
}
```

This is a **template**: leave `sha256` and `revision` empty. The adapter management command fills them in
when it installs, builds or packs the adapter (it seals the manifest), lists the
other files in the directory too, and records the platform on the launcher.
[The manifest reference](adapter-api.md#manifest) maps every adapter field to its
place in the document, and lists the `ext.adapter/v1` keys; an unknown key is an
error.

Use a unique lowercase name containing letters, numbers, or underscores; CTX
reserves its runtime, surface, and command names. Executable paths are file
names within the package. On Unix, the executable needs executable permissions.
On Windows, the `main.windows` entrypoint overrides `main`; Go builds require an
`.exe` name. Script packages can use supported `.ps1`, `.cmd`, or `.bat` entry
points on Windows.

Capabilities are the operations of the `ext.adapter` contract. The metadata
object carries the rest, and its lists are JSON arrays: `"surfaces": ["shell", "web"]`.
The documentation elsewhere writes fields in the shorthand `surfaces = "shell,web"`
to keep examples short.

Optional metadata includes `extra_keys`, `override_env`, and `go_entry`, and
files an adapter needs can be listed as further artifacts (a Go build ships only
the ones you list). Set `"selectable": false` for a share-only adapter with no
context selection. Declare separately installed share-space adapters in the package's `requires`
list and link each share space in `metadata["ext.adapter/v1"].share_dependencies`,
for example `"share_dependencies": ["credential:keychain"]` (see
[the manifest reference](adapter-api.md#manifest)). Legacy `dependencies_darwin`,
`dependencies_linux`, and `dependencies_windows` remain readable but cannot be
mixed with `share_dependencies`. Catalog selection installs missing dependencies;
manual package installation leaves them to the user. `go_entry` defaults to `.` and can point to a relative main package such as
`./cmd/ctx-my-tool`. Keep credentials outside package files and project selectors.

## 3. Implement the process contract

For a selectable adapter, CTX invokes the executable as follows:

| Invocation | Required behavior |
| --- | --- |
| `ctx-my-tool list` | Print one available selection per line on stdout. This capability is optional. |
| `ctx-my-tool validate SELECTION` | Check that the selection is usable; return nonzero for an invalid selection. |
| `ctx-my-tool doctor SELECTION` | Diagnose dependencies and selection health. The selection can be empty; diagnostics should not change configuration. |
| `ctx-my-tool run SELECTION -- ARGUMENTS...` | Execute the native command in the selected context and preserve its arguments and exit status. |
| `ctx-my-tool open SELECTION -- ARGUMENTS...` | Open the requested URLs or resources using the selected native context. |
| `ctx-my-tool share SELECTION -- SPACE ARGUMENTS...` | Implement the declared sharing space and its resource operations. |

Implement `validate`, `doctor`, and at least one of the last three operations.
Computer endpoints without a selector use `run -- ARGUMENTS...` when there is
no selection. Other operations and structured protocols are covered by the
[process reference](adapter-api.md#process-protocol).

Browser `list` output uses `name:profile` values; its native handlers receive the
profile portion as the selection. Set `selector_key = "browser"` for this route.
Browser sharing and management use their documented JSON protocols in addition
to the process arguments.

CTX provides `EXT_ADAPTER_API`, `EXT_ADAPTER_NAME`, `EXT_ADAPTER_COMMAND`,
`EXT_ADAPTER_REAL_COMMAND`, `EXT_PROJECT_DIR`, `EXT_PROFILE`, and declared values
through `EXT_ADAPTER_VALUE_<UPPERCASE_KEY>`. Use the provided real command path
when routing a native CLI behind a CTX shim, and honor native CLI/environment
overrides. Forward arguments as individual arguments, without constructing a
shell command from user input.

Keep result data on stdout and diagnostics on stderr. Exit codes are `0` for
success, `1` for validation/runtime failure, `2` for usage errors, and `127` for
a missing dependency. Adapters run as child processes; environment changes in
the adapter do not change CTX's parent shell.

Go adapters can parse invocations with:

```go
request, err := plugin.ParseAdapterInvocation(os.Args[1:])
// Handle the error, then dispatch request.Operation.
// request.Selection and request.Arguments preserve the invocation fields.
```

Import `github.com/webong/ext/pkg/ext-go/engine/plugin` (also re-exported by
`github.com/webong/ext/pkg/ext-go/cgoengine/pledge`; Go hosts calling into the C
engine use `github.com/webong/ext/pkg/ext-go/cengine/pledge`). The complete
[Go echo example](../examples/plugins/go/adapters/go_echo/main.go) implements the basic
handlers; the [shell echo example](../examples/adapters/echo/ctx-echo) shows the
same contract without the Go SDK. These examples echo arguments; replace that
behavior with your native integration.

## 4. Build and package

### Go source

```text
my-adapter/
  ext.json
  go.mod
  main.go
  templates/       # optional runtime assets
```

Initialize your own Go module and add published, pinned versions of the Ext SDK
modules your adapter imports. The source must build without workspace-relative
replacements. The compiled package contains only its declared runtime artifacts.

Build using an explicit toolchain command; the source must resolve published
dependencies independently of this workspace:

```sh
ext package build ./my-adapter --os linux --arch amd64 --output ./my_tool.zip -- go build -o ctx-my-tool .
```

The command runs in an isolated source copy with `GOWORK=off`. Only declared
artifacts are shipped. Declare artifact targets explicitly in `ext.json` and
choose any required cgo settings yourself. See [package authoring](package-authoring.md).

### Other languages or an already-built executable

Prepare a directory with only the manifest, target executable, and runtime files:

```text
ready-package/
  ext.json
  ctx-my-tool
  templates/
```

```sh
chmod +x ./ready-package/ctx-my-tool
ext package pack ./ready-package --os darwin --arch arm64 \
  --output ./my_tool-darwin-arm64.ctxadapter
```

`pack` seals the manifest and archives only the files and trees it declares;
it does not compile or convert executables. A Windows package must contain its
Windows entry point. Interpreted adapters still need their interpreter installed.

## 5. Install, review, and trust

On a matching platform:

```sh
ext package install ./my_tool.zip --sha256 <reviewed-archive-digest>
ext package inspect my_tool
# Review the installed manifest, executable, and runtime files.
ext package trust my_tool
ctx ls my_tool
ctx set my_tool local
ext package doctor my_tool
```

Use a selection your implementation actually returns; `local` is an example.
Installation validates the manifest, platform, and archive paths, copies files
to the active adapter store, and leaves a direct installation untrusted. It
does not compile source or execute adapter code. Trust records all package file
checksums and installs declared command shims where applicable. Editing package
files requires reviewing and trusting the changed content again. Trust allows
the adapter to execute with the user's permissions; it is not an OS sandbox.

For a ready directory containing the host executable,
`ext package test ./ready-package` validates the manifest and declared artifacts
without executing code. `ext package doctor` checks installed integrity, trust
and target compatibility; neither command proves behavioral conformance.
Authors should also exercise discovery, invalid selections, argument forwarding,
missing dependencies, and the native operations they declare.

## 6. Add specialized capabilities or publish

- **Browser resources:** declare `share` and `browser_share`; implement the
  [browser resource protocol](adapter-api.md#process-protocol).
- **Browser installation and sessions:** declare `share` and the implemented
  `browser_management` operations; use the
  [browser management contracts](browser-management.md). Preserve native
  consent and distinguish registration, session activation, and verified
  persistent installation.
- **Engine builds and transfers:** implement the manager operations documented
  in the [process protocol](adapter-api.md#process-protocol).
- **Graph discovery:** optionally implement
  [machine observation](adapter-api.md#machine-graph-observation).
- **Distribution.** Publish sealed platform archives through a package source.
  Its index selects the OS and architecture and pins each archive's digest.
  See [registry releases](source-management.md#publish-an-adapter-release).

Third-party adapters use the same contract as the adapters in the
[adapter repositories](adapter-repositories.md). Direct
installation does not require adding the adapter to CTX's optional catalog.

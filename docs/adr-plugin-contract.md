# ADR: Shared plugin contract

Status: implemented initial v1 contract in the Ext library. Consumer migrations
to the JSON binding require explicit integration; existing consumer
wire protocols do not become compatible merely by importing this package.

## Ownership

Ext supplies `github.com/webong/ext/pkg/ext-go`, alongside `src/ctx/web` and `src/ctx/system`.
Its implementations include `pkg/ext-go/engine/plugin/transport/inprocess`, `pkg/ext-go/engine/plugin/transport/jsonline`,
`pkg/ext-go/hashicorp`, `pkg/ext-go/engine/plugin/host/nativego`, `pkg/ext-go/wasm`, and `pkg/ext-go/cengine/cguest/backend`, with
additional backends able to implement the same public interface. HashiCorp
go-plugin is a dependency of the plugin library, while `pkg/ext-go/wasm` binds
the wazero implementation in its `runtime` package to the protocol-neutral
contract in `pkg/ext-go/core/wasm`; neither is a product adapter.
Adapters and ecosystem applications are consumers of these libraries.
The plugin library owns generic declarations, validation, exact selection,
admission sequencing, handshake checking, bounded invocation, and draining.
It has no product catalog, default installation location, native command map,
browser fallback, or built-in permission vocabulary.

Consumers define domain contracts, payloads, authorization, configuration,
discovery, package distribution, trust decisions, and endpoint authentication.
The library supplies the generic mechanics around them: `pkg/ext-go/cengine/pledge/host/store`
installs, upgrades, lists, removes and re-verifies packages, and
the C engine launches process plugins (`cgoengine/pledge.OpenProcess`, see below).
Product and native mechanisms selected through Ext belong in adapters, outside ext (see [adapter repositories](adapter-repositories.md)).
Portable integrity and plugin runtime implementations belong in the library.
A descriptor, graph
record, matching checksum, or successful handshake never grants authority.

## One contract, independent versions

There are three independent identities:

1. `apiVersion: ext.io.pc/v1` specifies the shared envelope and semantics.
2. `identity` pins a package ID, immutable revision, and optional release
   version. A revision must change with any selected artifact or configuration
   change, including changes that keep the same release version.
3. Each contract has a consumer-owned name and exact version. The library does
   not infer compatibility from semantic version ranges or choose a provider
   by name. Consumers resolve release preferences before selection.

`Descriptor` declares 1–64 unique contract references, each with 1–256 unique
operations. An operation may name a consumer-defined surface for admission.
For example, a consumer may use `observation` and `action`; Ext does not assign
permissions to those names. Capability and role catalogs remain domain data.

`Select` requires a contract and operation, optionally pins the complete
identity, and rejects zero or multiple matches. Declaration order has no
selection authority. Returned descriptors and session snapshots are copies.

`MatchHandshake` requires the selected identity and complete contract set,
including operations and surfaces, to match exactly. Ordering is insignificant.
Both capability expansion and reduction fail. This binds claims to a reviewed
selection; the transport and process owner must establish which peer made them.

## Host admission and lifecycle

`Open` validates the selected descriptor, calls the required `Verify` callback,
opens the caller-selected backend, and checks its handshake. A missing verifier
or authorizer fails closed. Verification must bind the selection to the actual
installed content and the consumer's trust policy before launch or connection.
`DirectoryDigest` provides portable integrity checking of a package directory,
including manifests and assets. It does not establish publisher authenticity.

`Session.Call` supplies the identity, correlation ID, selected surface, and
deadline. It validates the request and calls `Authorize` for every invocation
before dispatch. Policy callbacks receive copies. Domain-specific identity,
approval references, scope, and intent belong in the domain payload or a
consumer-owned backend. Credential values should use an explicit secret
delivery mechanism rather than ordinary invocation payloads. The library
cannot recognize arbitrary secret bytes and never logs payloads.

Sessions enter `ready` after admission and handshake. `Close(ctx)` changes to
`draining`, rejects new calls, waits for admitted calls, and closes the backend.
A drain deadline restores admission without closing the backend. Concurrent
close attempts receive `ErrDraining`. `Abort` immediately closes the transport.
Transport or response-integrity failures make the session `failed` and close
the backend; structured domain errors leave it usable. Calls are never retried
automatically, because a timed-out operation may already have taken effect.

The default handshake, call, and drain timeout is 30 seconds. `Options.Timeout`
sets the session bound; an earlier caller deadline wins. Backend implementations
must honor context cancellation and make `Close` interrupt outstanding I/O.

Each child has one lifecycle owner. A host using `supervisor` gets leases,
process trees, health, restart policy, secret resolution, resource controls,
and graph projection. It starts an already-authorized `supervisor.Spec`, uses
`EndpointReady` for its declared endpoint, and opens a session in
`ProtocolHandshake`. It drains the session before `Supervisor.Stop`, and uses
`Abort` on process failure or forced shutdown. Each restart needs a new session
and fresh handshake. The host must fence old session references when replacing
a process and own rollback of a multi-plugin composition. The plugin library
does not implement an additional process supervisor or composition database.
The HashiCorp backend delegates startup and cleanup to go-plugin's client;
the same child must not also be owned by another supervisor.

## Shared host and guest interface

`plugin.Endpoint` exposes `Handshake` and `Invoke`. `plugin.Backend` embeds it
and adds connection cleanup for hosts. `plugin.Guest` implements the endpoint
for plugin authors: it freezes the descriptor, validates each request, enforces
the guest's deadline bound, calls the required domain handler, and normalizes
responses and public errors. The handler still owns domain authorization.

`plugin.NewGuest` accepts a descriptor and `GuestOptions`; the same guest can
be served by `jsonline.ServeGuest`, `hashicorp.Plugin`, a native Go factory,
a WASI command, or the C ABI guest bridge. The host continues to
use one session (`pledge.Open` and `Session.Call`, from `cgoengine/pledge`) for every implementation. RPC bindings
may invoke guest handlers concurrently, so handlers must synchronize mutable
state. Transport shutdown does not itself destroy a shared guest endpoint.

New backends implement `Backend` on the host side and bind `Endpoint` on the
guest side. They preserve identity checking, cancellation, envelope limits,
per-call authorization, and error semantics. They do not add a provider switch
to the session's `Open`. Distinct domain APIs retain their own declared contracts.

Native execution inside the host cannot be forcibly terminated. Native Go
loaders/initializers are synchronous and handlers must honor contexts. C ABI
cancellation stops waiting, closes admission and defers handle destruction until
native work returns; `WaitClosed` observes actual cleanup. Both keep loaded code
resident for process lifetime. WASI cancellation closes its command pipes and
terminates module execution; blocking host-provided I/O still needs host
cooperation. These mechanics are explicit in backend profiles and the
[runtime authoring guide](plugin-runtimes.md).

## Package store

`store.New(root, Limits)` manages `packagekit` packages under a root the
consumer supplies; the library has no default location. A package directory
holds an `ext.io/v1` manifest and exactly the artifacts
it lists. `Install` copies from a source directory, refusing symbolic links,
non-regular files, oversize artifacts (`Limits.MaxArtifactBytes`, default
4 GiB), unlisted files and digest mismatches, verifies the staged copy, then
renames it into place. Artifacts an entrypoint references install as 0700 and
the rest as 0600. It never replaces an existing ID. `Upgrade` requires the
same ID, the same contract names and versions, and a new revision; operations
may change, so the consumer must re-review authority. The old install survives
any failure. `List` re-verifies every package and fails closed. `Installed`
offers `Verify`, `ArtifactPath(name)` (a verified path) and `Digest`
(`DirectoryDigest`, for consumer trust records). The store is not safe against
concurrent mutation by several processes, and a digest is integrity, not
publisher trust.

`Store.Verify` checks every package under the root and reports each result
instead of stopping at the first, so a caller can show everything that is wrong.
`store.NewLayered(stores...)` is a read-only view over several stores in
priority order: a package ID is served from the first store that holds it, so a
user installation can shadow a system one. Roots and order come from the
consumer. A damaged winning copy fails closed rather than falling back to a
later store, shadowed copies are never read, and no root is created.
`Layered.Verify` reports what `Load` and `List` would serve.

`Store.ListUnverified` (and `Layered.ListUnverified`) enumerates what is installed
without hashing anything: it returns each package's manifest and directory, and
reports the entries it could not read (a manifest that does not decode or
validate, a directory that does not match its manifest, a stray file) separately,
as `Check` values with a non-nil error, so one broken package never hides the
others. It costs one directory listing and one manifest read per package, where
`List` and `Verify` hash every artifact; with a 20,000-file tree installed that
is about 80 microseconds against 1 to 2 seconds. The result is unverified: content
is checked only by `Installed.Verify`, `host.Open` and `ArtifactPath` (against the manifest read at listing time, before any subsequent manifest changes), and nothing
may be launched or trusted from it directly. `List` and `Load` are unchanged and
still fail closed. `Installed.Name`, `Version`, `Supports` and `IsExecutable` read
only the manifest and are safe on an unverified package.

A package host chooses a manifest path relative to the package root. Ext
uses `ext.json` and accepts historical `plugin.json` packages when `ext.json`
is absent. Existing library entry points without a layout still use
`plugin.json`. A host can select a different path using
`ext_pledge_store_open_with_layout`, the described store's `layout` option, or
`store.NewWithLayout` in Go. A pinned archive uses the same layout, and
snapshots retain the selected manifest's bytes and path.

The manifest's path is reserved, including within an artifact tree. Other
files, such as an npm `package.json`, can be declared as ordinary artifacts.
The selected manifest must declare `ext.io/v1` in `apiVersion`.

### Manifest license and metadata

A manifest may carry an optional `license` (an SPDX expression, recorded and
never interpreted) and an optional `metadata` map for data a consumer defines.
Metadata keys are namespaced and versioned, such as `kvlite.module/v1`; each
value is a JSON object. ext checks only the key shape and the bounds (64 keys,
64 KiB per value, 256 KiB in all). It never interprets a value, and a value never
grants authority, selects a backend or establishes trust. Because the manifest
is part of the package directory, the trust digest covers metadata. A consumer
reads its own key and ignores the others.

These are additive fields of `ext.io/v1`. Decoding rejects unknown fields,
so a host older than this change rejects a package that uses either field. That
is deliberate: a host must not silently ignore a requirement it does not
understand. A package that sets neither field is unchanged and stays readable by
older hosts. Consumer-specific values belong in metadata, not in new core fields:
an ABI version is an `Entrypoint.Protocols` token, and a consumer-specific entry
symbol or driver name goes under the consumer's own metadata key.

A package with no entrypoints is a source-file package: `packagekit` lists the
payload files and declares no command, and the consumer chooses the runtime and
the file to run (`Manifest.SourceOnly`, `Manifest.Artifact`).

### Tree artifacts

A large vendored dependency tree is one artifact with `kind: "tree"`, instead of
one manifest entry per file. Its `path` is a directory and its `sha256` is
`plugin.DirectoryDigest` of that directory, so files inside may use any case and
do not count toward the 4096-artifact limit. A tree may hold only regular files
and directories; symbolic links and special files are rejected, so an author
materializes links when staging. It must not overlap another artifact. An entrypoint may
name a tree, as the `go-source` runtime of `pkg/ext-go/yaegi` does, except under
the `process` runtime, which starts a single executable file. `SourceManifest` in `cengine/pledge/packages`
turns a directory path into a tree artifact, `cgoengine/pledge.TreeDigest(root, dir)` has the engine compute its
digest, and
`Installed.ArtifactPath(name)` returns the verified directory.

`store.Limits` bounds a tree: `MaxTreeFiles` (default 250000), `MaxTreeBytes`
(default 16 GiB) and, per file, `MaxArtifactBytes`. Install copies the tree with
those bounds, keeps each file's owner-execute bit (permission bits are not part
of the digest and so are not integrity-protected), and verifies the staged copy
against the manifest. Every `Verify`, and therefore every `host.Open`, rehashes
the tree, so very large trees make opening slow; hosts that open often should
keep the process running. Manifests that use trees need a library that knows the
field, since older readers reject unknown manifest fields.

### Entry points and directory names

The manifest names the exact artifact file on every platform. The store does
not search `PATHEXT` or add extensions: a search would let a different file
run than the one whose digest was verified. A package that ships an executable
for Windows therefore names a file such as `bin/provider.exe`, using a
platform-specific artifact (`os`/`arch`) where it also ships other systems.
`process.Start` checks this up front on Windows and reports that the launch
path needs an executable extension (`.exe`, `.com`, `.bat` or `.cmd`),
instead of Go's "executable file not found".

A package ID may contain `/`, so its directory name encodes it as `%2f`. `%` is
not valid in an ID, so the encoding is unambiguous, and it is legal in Windows
and Unix paths. Treat `Installed.Directory` as an opaque path: pass it as an
argument or working directory, and never build a shell command string from it,
because `cmd.exe` batch files expand `%`-sequences.

## Process backend

(2026-12-16: hosts launch a process plugin through the C engine with `pledge.OpenProcess`,
which keeps the rules below; the Go launcher described here is the test harness
`engine/plugin/plugintest/refhost/process`.)
`process.Start(ctx, Command)` launches the consumer's command and returns a
`plugin.Backend` for a session over the child's stdin and stdout with the
JSON-line binding. `Command.Path` and `Args` are the whole launch decision, so
a consumer can run a managed interpreter over a package script. The child gets
a scrubbed environment, `PATH` plus `SystemRoot` on Windows plus explicit
`Env` entries, never the host environment. Stderr is retained up to
`StderrBytes` (default 4096) and is untrusted. Canceling a call, a transport
failure or `Close` kills and reaps the process, and a closed process answers
`plugin.ErrClosed` thereafter. Frames are limited to 24 MiB. Remote errors
carry `retryAfterMilliseconds`, bounded by `plugin.MaxRetryAfterMilliseconds`
(one year). Verification and authorization stay with the session.

## Host helper, dotted methods and authoring

*(2026-12-16: production Go hosts use `cengine/pledge/host` and
`cengine/pledge.OpenProcess` over `lib/pledge`; the pure-Go `engine/plugin/host`
and `process.Start` helpers described below moved to the test-only harness
`engine/plugin/plugintest/refhost`.)*

`host.Open(ctx, installed, host.Options)` re-verifies an installed package,
starts it through `process.Start` and completes the handshake. `Options.Launch`
overrides the command (for a managed runtime over source files), `Authorize`
defaults to allowing every operation the reviewed descriptor declares, and
`Timeout` defaults to 10 minutes. `Process.Call(ctx, method, params, result)`
JSON-encodes params (nil is null) and decodes the payload. `Close` drains for
5 seconds, then aborts.

A consumer that names an operation with one string uses
`Descriptor.ResolveMethod`: the longest declared contract name that prefixes the
method wins and the rest is the operation; if none does, the first dot-separated
segment selects the one declared contract whose name starts with that segment
plus a dot. Anything else is unresolved. `plugin.Method` is the inverse.
Guests use `jsonline.ServeFunc(ctx, descriptor, fn, options)`, where fn receives
`Contract.Name + "." + Operation`. An ordinary error becomes a `provider_error`
remote error whose message (cut to 4096 bytes on a character boundary) reaches
the host; `RedactErrors` sends a generic message instead.

`ExecutableManifest` and `SourceManifest` in `cengine/pledge/packages` build manifests
from files, sealed by the engine (lib/pledge's `package_seal`); `store.WriteManifest` writes one
beside its artifacts. The executable form is sealed for the running GOOS/GOARCH, so the file's
digest is its revision, and declares entrypoint `main` for the `process` runtime (`process.Profile`)
speaking `ext.io.pc/v1`. The source form is a portable package (no target): it lists files as
artifacts named by their paths, and its revision is the digest of its canonical manifest. `packagekit.LoadDescriptor` reads a descriptor from a manifest or a
bare descriptor file.

## JSON-line binding

`jsonline.NewClient` and `jsonline.Serve` operate on a supplied
`io.ReadWriteCloser`. This supports local IPC or process pipes supplied by the
host; the binding does not discover endpoints, launch commands, or authenticate
network peers. Closing the connection must unblock its reads and writes.

Messages are single UTF-8 JSON values followed by LF, with a maximum JSON frame
size of 24 MiB (excluding LF). Unknown envelope fields, duplicate JSON keys,
trailing values, and nesting deeper than 64 levels are rejected. Payload fields
are opaque JSON governed by the consumer's contract. Protocol stdout must be
kept separate from diagnostic stderr when used over process pipes.

The first request uses `operation: session.hello`, `id: hello`, the shared API
version, empty plugin/contract identities, and a deadline. Its response payload
is the descriptor. Subsequent requests carry the selected identity, exact
contract reference, operation, declared surface, deadline, and optional payload.
The server validates the envelope before calling its domain handler. The server
handler is responsible for its own consumer authorization and must honor its
context. The supplied server caps each operation at 30 seconds by default;
`jsonline.Server.MaxCallDuration` configures this bound independently of caller
deadlines. The client uses the earlier host/request deadline, or 30 seconds when
neither has one.

Every response echoes the request ID and API version, with exactly one of
`payload` or `error`. A successful empty result uses JSON `null`. Errors have a
stable `code`, bounded `message`, and optional nonnegative
`retryAfterMilliseconds`. Domain errors returned as `plugin.RemoteError` retain
their category. Other server-handler failures become `operation_failed`, with
generic text. Error text from a plugin remains untrusted diagnostic data.

Calls on one JSON client are serialized. Cancellation while waiting for the
transport gate is bounded; cancellation during I/O closes the connection.
A session treats backend cancellation as terminal and requires a fresh session.
Closing the transport does not imply termination of a separately supervised
process. There is no automatic replay, idempotency, streaming-event channel,
server-initiated callback, or reconnect in v1. Domains can define bounded polling
methods and use separately declared channels for streams.

## HashiCorp backend

`github.com/webong/ext/pkg/ext-go/hashicorp` implements HashiCorp go-plugin's
`Plugin` and `GRPCPlugin` interfaces, supporting both net/rpc and gRPC for hosts
and guests. It is a library implementation alongside JSON-line transport.
The shared plugin core has no HashiCorp imports; importing the HashiCorp backend
brings in the pinned go-plugin dependency and its RPC dependencies.

The native launch handshake, Ext descriptor handshake, and consumer contract
versions serve separate purposes. The magic cookie is a launch convention,
not authentication. Configure upstream `SecureConfig`, `AutoMTLS`/TLS,
environment, logging, and startup limits as appropriate to the host's policy.
The Ext verifier still runs before `hashicorp.Connect` may start a process.

`Connect` takes ownership of a dedicated go-plugin client and dispenses the Ext
interface. The backend closes the client and kills its process when the Ext
session closes or fails. Set `StartTimeout`: cancellation returns promptly,
but cleanup of an in-progress native startup waits for that startup to finish.
Hosts that use native `Dispense` directly retain responsibility for `Client.Kill`.

Existing go-plugin interfaces use `ConnectInterface` with a consumer-supplied
translation to `plugin.Backend`. Their existing method signatures and payloads
must be mapped explicitly; a runtime framework cannot infer domain semantics.
The translation must provide a verified descriptor and honor cancellation.

The gRPC service schema is `pkg/ext-go/hashicorp/runtime.proto`: the service
`ext.io.v1.Runtime` (`ext.plugin.v1.Runtime` until 2026-12-17), with `Handshake` and `Invoke`. It uses standard
protobuf `Empty` and `BytesValue` messages carrying Ext JSON envelopes, so other
languages can generate service stubs without a custom codec. Use the supplied
`hashicorp.GRPCServer` factory for transport message limits. net/rpc checks the
JSON limit after upstream Gob decoding; its upstream decoder is not an
untrusted-input memory boundary. Cancellation closes the dispensed net/rpc
connection, while gRPC cancels the binding's in-flight requests. Neither path
retries a call automatically.

Native broker callbacks, streaming interfaces, and reattachment remain explicit
upstream features that consumer bindings can use. This backend's standard Ext
interface currently exposes unary handshake/invocation. See
[`pkg/ext-go/hashicorp/README.md`](../pkg/ext-go/hashicorp/README.md) for host and guest
usage and process examples.

## ext adapter adoption

`plugin.AdapterDescriptor` maps existing adapters to `ext.adapter@2.0`.
The internal binding preserves legacy adapters' declared native API versions.
Capabilities, computer hook/plugin capabilities, and declared browser management
support become operations. Installed identity is `ext.adapter/<name>` with a
`sha256:<directory digest>` revision.

The ext adapter loader's capability queries use the shared contract lookup.
Trust checks validate the shared descriptor and use the shared directory
digest implementation. The sorted path/file-hash format is unchanged, so
existing trust records remain usable. Special files and paths with line breaks
are rejected along with symlinks.

The argv/environment/stdio adapter protocol is an explicit compatibility
binding. Ext shell adapters can carry interactive or binary streams without
wrapping those streams in JSON. Their package manifest and checksum provide
the selected descriptor; they do not pretend to perform a JSON handshake.
Command execution retains existing trust checks and invocation behavior.
Native commands such as `ctx plugin computer <adapter>` still invoke the
selected adapter's product-specific plugin operation.

## Consumer mapping

| Consumer | Shared mechanics | Consumer-owned contract and policy |
| --- | --- | --- |
| Adapters | Descriptor validation, operation lookup, directory integrity; library backends when needed | `ext.adapter`, argv/stream binding, context selection, native behavior in adapters |
| Application plugin packages | Selection, handshake, admission sequencing, call envelopes, draining | Roles, package and worker identities, surfaces, permits, approval, secrets, reconciliation |
| Application platform extensions | The same host mechanics where applicable | Contribution points, route mounting, schema restrictions, generations and composition rollback |
| Device-facing plugins | Selection, verified package identity, bounded transport, structured errors | Display/content/device methods, domain adapters, device grants, runtime choices |

A consumer's existing plugin and platform-extension envelopes can be translated
by a consumer-owned `plugin.Backend` while implementations migrate. Existing
envelopes that use a `session.hello` method likewise need an explicit translation
or a new native binding; sharing a hello method name does not make the
envelopes compatible. The generic library must not detect any product by name
to choose a translation.

Browser augmentation source packages, userscript approval, extension signing,
native installation, and UI contribution semantics remain in their owning
domain or adapter. A common package descriptor can declare those capabilities
without moving their implementation into the plugin core.

## Compatibility and validation

Treat the v1 wire fields, exact matching rules, and failure behavior as a public
contract. Unknown fields fail strict decoding; protocol additions that require
new wire fields need a separately supported API version. New domain methods
can be declared without changing the generic protocol, and independently
versioned domain contracts may coexist in a descriptor.

Run the end-to-end example with `go run ./examples/plugins/go/plugin`. Contract, admission,
drain, integrity, malformed-frame, cancellation, concurrency, and Ext compatibility
tests live under `pkg/ext-go/engine/`, `pkg/ext-go/engine/plugin/transport/jsonline/`, and `src/ctx/internal/adapter/plugin_test.go`.
HashiCorp tests under `pkg/ext-go/hashicorp/` launch real subprocesses over both
RPC protocols with checksum verification and automatic TLS. They cover host
admission, concurrent requests, structured errors, mismatch, cancellation, and
cleanup. These tests require permission to bind local IPC sockets.

## SDK layers and compatibility policy

The additive SDK implementation is described in [Plugin SDK](plugin-sdk.md).
It adds typed authoring, bounded schemas, configuration instances, optional health
and pull-stream contracts, metadata observers, portable package preflight and
conformance tooling. The existing v1 envelopes and native process ownership stay
compatible. Protocol preference is resolved from reviewed metadata before
opening a binding; no new hello fields are sent to v1 guests.

The TypeScript SDK supplies both sides of the v1 JSON-line contract. Frozen
fixtures and real Go/JavaScript examples cover interoperability. In-process,
JSON-line and both HashiCorp RPC bindings run a common conformance suite.

Scope: this SDK belongs to Ext. Migration of consumer repositories and their
pinned dependencies is separate from the SDK implementation.

# Shared engine services

`ext_pledge_services_call(operation, input, length, &out)` runs a pure bounded JSON service.
It never discovers, launches, authorizes, or changes files. Input obeys the same
24 MiB, UTF-8, duplicate-key and nesting rules as plugin envelopes. Unknown fields
in service-owned structures are rejected. Unknown operations return
`EXT_PLEDGE_UNSUPPORTED`. Free every successful output with `ext_pledge_buffer_free`.

| Operation | Input | Successful output |
| --- | --- | --- |
| `descriptor.validate` | Descriptor | Detached descriptor |
| `descriptor.match` | `{selected,actual}` | `null` |
| `descriptor.select` | `{candidates:[Descriptor],requirement}` | Unique descriptor |
| `descriptor.requirements` | `{descriptor,requirements:[]}` | `null` |
| `protocol.negotiate` | `{preferred:[string],offered:[string]}` | First common preferred protocol |
| `request.validate` | `{descriptor,request}` | Validated request |
| `response.validate` | `{response,requestID:string}` | Validated response |
| `schema.validate` | Schema | Detached schema |
| `schema.check` | `{schema,value}` | `null` |
| `envelope.validate` | `{kind:"request"|"response",envelope,schema?}` | Validated envelope |
| `route.resolve` | `{hosts,guests,bridges?,requirements?}` | Route |
| `package.validate` | Manifest | Detached manifest |
| `package.select` | `{manifest,name,environment}` | `{entrypoint,artifact,protocol}` |
| `package.resolve` | Array of manifests | `{order,bindings}` |
| `package.resolve_for` | `{packages:[Manifest],os,arch}` | `{order,bindings}` |
| `package.routes` | `{packages:[Manifest],os,arch,consumer}` | `[{contract,operation,provider}]` |
| `package.execution` | `{packages:[Manifest],os,arch,root,max_hosts?}` | `{root,nodes,order}` |
| `package.graph` | `{packages:[Manifest],os,arch}` | `{schema,transaction}` |
| `catalog.validate` | Artifact index | Validated index |
| `catalog.select` | `{index,target}` | `{url,sha256}` |
| `bundle.plan` | Bundle (`ext.bundle/v1`) | `{order,bindings}` |
| `resource.request.validate` | `{operation:"list"|"inspect",request}` | The request |
| `resource.response.validate` | `{operation,provider,request,response}` | The response |
| `resource.error.validate` | `{operation,request,error}` | The error |
| `resource.operation.select` | `{descriptor,inspection,requirement}` | Inspected operation |
| `resource.call.validate` | `{selection,payload}` | The payload |
| `resource.call.request.validate` | `{resource,contract,operation,input}` | The call request |
| `resource.result.validate` | `{selection,payload}` | The result payload |
| `frame.validate` | One tagged frame (`progress` or `reverse_request`) | The frame |
| `endpoint.check` | Endpoint | The endpoint |
| `endpoint.validate` | `{endpoint,policy}` | The endpoint |
| `handoff.outer.validate` | `{envelope,policy?}` | Outer handoff envelope |
| `handoff.request.validate` | `{descriptor?,request,policy?}` | Inner handoff request |
| `handoff.response.validate` | `{response,requestID,nonce,expectedDescriptorDigest?,policy?}` | Inner handoff response |
| `mobile.peer.binding.validate` | `MobilePeerBinding` | Validated binding |
| `mobile.peer.select` | `{candidates,requirement,policy?}` | Selected binding |
| `peer.directory.request.validate` | `ext.peer.directory/v1` `list` request | The request |
| `peer.directory.answer` | `{directory,request,bindings,maxBytes?}` | `{bindings,truncated}` |
| `peer.directory.result.check` | `{directory,request,result}` | The result |
| `sandbox.boundary.accept` | `{accepted?,boundary}` | `null` |
| `sandbox.policy.validate` | Policy | The policy |
| `sandbox.grant` | `{request,policy}` | `{grant,refused}` |
| `sandbox.required` | Grant | The classes it needs enforced |
| `sandbox.capabilities.validate` | Capabilities | The capabilities |
| `sandbox.enforce` | `{grant,capabilities,accept?}` | `{code,outcome}` |
| `sandbox.report.validate` | Report | The report |
| `sandbox.sandboxed` | Report | Whether it was sandboxed |
| `sandbox.plan` | `{request,policy,accepted?,capabilities,acceptUnenforced?}` | `{code,report}` |
| `sandbox.admit` | `{report,accept,policy}` | `null` |
| `sandbox.admission.request.validate` | `ext.sandbox.admission/v1` `run` request | The request |

Requirements use `{contract:{name,version},operation,identity?,provider?}`.
`provider` selects a package ID across revisions; a nonempty selector and an
exact `identity` pin are mutually exclusive. Missing, null or empty `provider`
means no named selection. Matching multiple revisions remains ambiguous; the
resolver never chooses a latest revision. Package `requires` uses the same rule.
Package requirements additionally allow optional `os` and `arch` conditions,
using the same exact tokens as artifacts; empty or omitted conditions match any
target. These conditions are package-planning fields, not descriptor selectors.
`package.resolve_for` accepts `{packages:[Manifest],os,arch}` with both target
tokens required, and resolves only matching requirements. It validates every
manifest and requirement before selection, including inactive requirements.
The original array-based `package.resolve` rejects conditional requirements:
callers must provide a target rather than accidentally resolve all platforms.
`bundle.plan` uses its declared target for the same selection. Resolution never
changes stored manifests, verifies execution compatibility or grants approval.
Route profiles
use the public BackendProfile JSON fields. Route requirements use lowercase
`concurrent`, `nativeStreaming`, and `nativeCallbacks`. Direct routes are preferred;
a bridge is considered only when declared, with exact common protocol and the
intersection of all four endpoint feature sets. This performs no discovery or
version translation.

A profile may state its sandbox `boundary`: `in-process`, `process`, `confined`,
`runtime`, `container` or `kernel` ([the sandboxing ADR](../../docs/adr-sandboxing.md)).
Requirements may list the `boundaries` a consumer accepts, distinct levels; an empty
or absent list accepts any. A route's `boundary` is its guest's, and a bridge does not
change it. A route that meets the transport requirements but not the boundaries is
skipped; when every such route was skipped for its boundary the result is
`EXT_PLEDGE_DENIED`, otherwise `EXT_PLEDGE_UNSUPPORTED`. `testdata/v1/route-cases.json` is the
contract, run by `tests/fixtures.c` and by every engine binding's `RouteFixture`.

Endpoints are the loopback listeners a plugin's result declares (`pkg/ext-go/
engine/plugin/endpoint`). `endpoint.check` reads one strictly (unknown and duplicate
fields and wrong types are refused) and applies the rules no policy changes: a
scheme of `ws`, `wss`, `http`, `https` or `tcp`; an address that is a host and a
port, the host being `localhost` or a loopback IP literal (`net.SplitHostPort` and
`net.ParseIP` are followed, so `[::1]:80`, `[::ffff:127.0.0.1]:80` and `127.0.0.1:80`
pass and `127.1:80`, `10.0.0.1:80` and a zone do not); a path of at most 1024 bytes
that begins with `/` and holds no `?`, `#`, `\`, control character or space; a token
of at most 512 bytes with no control character or space; and an expiry. It answers
`EXT_PLEDGE_INVALID` for a malformed endpoint and `EXT_PLEDGE_DENIED` for one that is not on a
loopback host, in the order of the Go rules (the first rule broken decides).
`endpoint.validate` takes `{endpoint,policy}` with `policy` =
`{schemes?:[string],maxLifetimeMilliseconds?:int,now?:RFC3339}` and adds what a host
admits: `EXT_PLEDGE_DENIED` when no scheme is admitted or this one is not, `EXT_PLEDGE_INVALID`
for a policy naming a scheme there is none of or an expiry beyond the lifetime (an
hour unless the policy says otherwise), and `EXT_PLEDGE_EXPIRED` for one already past. A
policy with no `now` reads the wall clock. Expiry is compared to the nanosecond.
Times are RFC 3339 and nothing else: Go also accepts a few non-RFC spellings (an
offset of 24 hours, a comma before the fraction, year 0000), which the engine
refuses. An outcome is a status, never text: an endpoint is a credential, and no
part of one is copied into an error. The grant (a lifetime tied to a session,
one-time tokens, dialing) is the binding's.
`testdata/v1/endpoint-cases.json` states 213 outcomes every binding must reproduce.

Package environments use `{os,arch,runtimes,sharedVersions}`. `runtimes` maps names
to installed backend profiles; `sharedVersions` maps host libraries to exact
versions. Dependency plans reject cycles, duplicate identities and ambiguous
providers. Providers precede consumers; otherwise traversal is ordered by the
SHA-256 of canonical identity JSON, matching the Go reference.

Schemas support the bounded Ext vocabulary, not arbitrary JSON Schema. The
reference is `pkg/ext-go/engine/plugin/validate/schema/schema.go`; required fields, unknown properties,
Unicode string length, item limits, enums and numeric constraints are checked by
C. Integer-valued schema bounds must use integer JSON syntax and fit int64.

`envelope.validate` validates a universal `ext.io/v1` request or response envelope
(`kind` `"request"` or `"response"`, verbs `observe`, `prepare`, `execute` and
`verify`, plus claim, outcome, privilege, coverage and evidence rules) and, when
`schema` is supplied, validates `envelope.data` against that bounded schema.

Artifact paths reject traversal, empty components, backslashes, colons, NUL,
line breaks, Windows device names, and trailing dots/spaces. Duplicate paths use
Unicode 17.0.0 simple lowercase, pinned in `src/unicode_lower.h`; the Go module
owns the generator, `pkg/ext-go/cgoengine/tools/unicode_lower.go`. Unicode versions
in older Go toolchains can differ.
Do not interpret a validated path or checksum as a trust grant.

Duplicate names and paths, and tree overlap, are decided by sorting the
artifacts, so validation costs O(n log n) in the artifact count, and
`package.resolve` finds providers through an index built once per call. Both used
to compare every pair or scan every manifest per requirement, which took minutes
on a manifest that fits in one frame. `tests/limits.c` keeps that from coming
back: it checks verdicts against a naive reference and bounds CPU time at the
documented limits, and `tests/fuzz.c` is a libFuzzer target for the parsers and
validators (see the comment at its top for how to run it with a time limit).

Package and plugin identifiers may contain `/` and `.` after the first character,
so an identifier such as `a/../b` or `a//b` is valid. Nothing in the engine
builds a filesystem path from one. A binding or application that does, for
example to place an installed package in a directory, must encode it first (the
Go store replaces `/` with `%2f`) and must not join it into a path as written.

## Sandbox rules

The contract of [the sandboxing ADR](../../docs/adr-sandboxing.md), held to
`testdata/v1/sandbox-cases.json`. These operations decide; none of them confines anything or looks at
the machine.

A **policy** is what code may touch, and everything it leaves out is denied. One shape serves as the
request (what a package needs), the policy (what the caller allows) and the grant:

```json
{
  "filesystem": [{"path": "/work", "access": ["read", "write"]}],
  "network": {"mode": "proxy", "hosts": [{"host": "api.example.com", "port": 443}]},
  "process": {"children": true},
  "devices": ["gpu/0"],
  "resources": {"memoryBytes": 1073741824, "wallTimeMs": 60000},
  "environment": {"names": ["HOME"], "entries": ["LANG=C"], "secrets": [{"name": "TOKEN", "ref": "keychain:token"}]},
  "lifecycle": {"mode": "workspace", "name": "w1"},
  "desktop": {"mode": "own"}
}
```

- `sandbox.grant` is the overlap of a request and a policy, with what was refused. A request never
  grants anything, and the values it gives for the environment are never used. To grant a policy as it
  stands, pass it as the request too. A policy whose lifecycle keeps or restores state must name it.
- `sandbox.enforce` checks a grant against the **capabilities** of what will run it:
  `{boundary, driver?, classes: {name: {enforced, reason?}}}`. A class that is not listed is not
  enforced. A grant that needs one the caller did not `accept` unenforced must not run. That is an
  answer rather than a failure, so that the caller can show which: its `code` is `"unsupported"`, and
  `null` when the launch may go ahead. **Check `code`.**
- `sandbox.plan` is the whole decision before a launch: the boundary is accepted (else
  `EXT_PLEDGE_DENIED`), the grant computed and its enforcement checked. It answers with `code` as
  `sandbox.enforce` does, and with the **report** to record.
- `sandbox.admit` decides on a report another runner made: it is well formed, its boundary is one of
  `accept`, it is sandboxed (`confined`, `runtime`, `container` or `kernel`, every class enforced,
  neither an open network nor the user's desktop) and its grant stays within `policy`.
  `EXT_PLEDGE_DENIED` is a report that does not meet them. A report states its `grant` and `enforced`
  even when they are empty.

Unknown fields are refused, and a `null` field means the same as one left out.

## Confined launches

These start or describe real processes, so they are in the host library only, not among the pure
services. A launch that names a `sandbox` is confined by an OS driver before the program runs, for good,
with everything it starts:

```json
{"grant": {"filesystem": [{"path": "/opt/tool", "access": ["read", "execute"]}]}, "runner": ["lifecycle.fresh"]}
```

- Where it goes: the `backend` of a `host` (`process` and `command`), a graph package's `launch`, and
  `process_start` of a command graph or scope. In C, `ext_pledge_host_set_sandbox`.
- `grant` is a policy as above. `accept` lists the classes to run without, `runner` the ones the caller
  enforces itself (a fresh workspace, a wall clock). A grant is for a fresh workspace unless it says
  otherwise, and no driver makes one: name `lifecycle.fresh` in `runner` when each run gets its own, or in
  `accept` to do without. `secrets` gives the values of the grant's secrets by
  name. `driver` picks one by name when there are several. `desktop` gives the sockets of a desktop of the
  program's own (`runtime_dir`, `x11_dir`). `report_fd` is a descriptor the child writes
  `{"report":...}` and a newline to, once it is confined and before the program can write anything.
- **Nothing runs unconfined.** `EXT_PLEDGE_UNSUPPORTED` is a class nobody enforces here, or a platform
  without a driver; `EXT_PLEDGE_DENIED` a grant that does not let the program itself be executed;
  `EXT_PLEDGE_IO` an OS that refused. `sandbox_prepare` answers the same without starting anything, with
  the report that says which class is missing. `sandbox_drivers` lists what this machine enforces.
- **A launch without a `sandbox` runs as before, with the user's whole authority, and says so**:
  `boundary` (a host), `process_boundary` (a command node) and `observe` (a graph) answer
  `{"boundary":"process"}`, or the full report of a confined one.
- The program's environment is what the launch gives, then the grant's `entries` and secrets. A name may
  appear once. A confined guest gets no `PATH` from the host.
- Only the descriptors the launch names are open in the program.
- A command may have both a `sandbox` and a `terminal`. The terminal is the launch's, not the grant's: the
  program may use it and open it by name (`/dev/tty`), and no other.
- A path in a grant covers what is below it. It is matched after links are resolved, so give the real
  path: on macOS `/private/tmp`, not `/tmp`. On Linux a path that does not exist at launch grants
  nothing.
- What a program needs to start, the system's libraries and its loader (read only), `/dev/null`,
  `/dev/zero` and the random devices, is always there and is not part of the report's grant.
- A confined program may signal itself and what it started, and nothing else of the user's. On Linux that
  takes Landlock ABI 6 (Linux 6.12): an older kernel lets it signal the user's other processes.
- **Named hosts** (`"network": {"mode": "proxy", "hosts": [...]}`) go through an HTTP proxy the engine runs for
  that one launch, and nothing else of the network is reachable: on Linux the program is in a network of its
  own that holds only the proxy, and on macOS the one port it may connect to is the proxy's. The program
  finds it in `HTTP_PROXY`, `HTTPS_PROXY` and the same names in lower case, which the launch may then not set
  itself. It takes `CONNECT host:port` and `http://` requests; a host and port the grant does not name is
  answered 403 and is never looked up. A named host is matched as it is written, so its address is another
  host. A name that leads to a loopback or link-local address is refused, unless the grant says
  `localhost` or the address. A program that ignores those variables has no network. On macOS a program
  that leaves checking certificates to the system (Apple's `curl`) cannot, since that service would
  fetch what a certificate names from outside the sandbox; one that reads its own certificates can.
- A grant confines a process the engine starts. A guest inside the host's process, a shared library or
  source the host interprets itself, has the host's access and takes no grant: a `sandbox` on any other
  backend is refused. An interpreter started as a process is confined like any program, and its grant
  must let it read the source.

| | Linux | macOS | Windows |
|---|---|---|---|
| driver | `landlock` (Landlock, seccomp, limits, namespaces) | `seatbelt` | `appcontainer` (AppContainer, a job) |
| files, devices, environment | yes | yes | yes |
| no network, open network | yes | yes | yes |
| named hosts | where unprivileged namespaces are allowed | yes | yes |
| no child processes | yes | yes | yes |
| CPU time, open files | yes | yes | no |
| memory | yes | no | yes |
| CPU share, process count | no | no | yes |
| a desktop of its own | where unprivileged namespaces are allowed | no | no |

Ports, wall time and total bytes written are enforced by no driver yet. Android and iOS have none, so there
every launch with a `sandbox` is refused.

On Windows:

- A container reads what Windows opens to every app, which is the system and `C:\Program Files`, whatever the
  grant says. That is this platform's "what a program needs to start".
- A granted path names the container in its access list while the program runs, and no longer once the
  launch is closed. For a large directory Windows takes time to do that to everything below it. A path whose
  access list the user may not change is refused, unless the container has the access already.
- `LOCALAPPDATA`, `TEMP` and `TMP` are always there and name a folder of the container's own, which the
  program may write and which is deleted with it. Windows finds it through the host's own `LOCALAPPDATA`.
- A program that may not start others has no console, not even a hidden one: Windows would have to start a
  process for it. Its standard input, output and error are the launch's as ever.
- The program needs `SystemRoot` in its environment to use the network, as any Windows program does.
- Neither an open network nor a grant of hosts lets the program connect to this machine directly, so a
  `command` guest cannot be confined; a `process` guest can.
- It can neither read nor write the clipboard, and cannot open the `NUL` device by name.
- `report_fd` is a `HANDLE`, which the engine writes before the program runs.

## Native integrity functions

- `ext_pledge_sha256`: bytes to a 32-byte digest.
- `ext_pledge_package_verify`: validate a manifest and hash its listed artifacts.
- `ext_pledge_directory_digest`: hash sorted slash-relative file paths and file digests
  using the existing CTX trust-record format.
- `ext_pledge_artifact_digest`: hash one artifact addressed by a portable relative path
  under a root (a file's SHA-256 or a tree's directory digest), without following symlinks.
- `ext_pledge_store_digest`: verify one installed package under a caller-supplied store
  root, reject unlisted files, and return its directory digest.
- `ext_pledge_store_open_with_layout`, `ext_pledge_layered_open_with_layout` and
  `ext_pledge_store_digest_with_layout` accept a package-relative manifest path
  and an optional fallback. The described API takes the same settings as
  `"layout": {"manifest_path": "config/peer.json"}`. The fallback applies only
  when the primary file is absent. Legacy entry points select `plugin.json`.
- `ext_pledge_store_open`, `ext_pledge_store_close`, `ext_pledge_store_install`, `ext_pledge_store_upgrade`,
  `ext_pledge_store_replace`, `ext_pledge_store_remove`, `ext_pledge_store_load`, `ext_pledge_store_ids`,
  `ext_pledge_store_install_archive`, `ext_pledge_store_receipt`: the
  package store. A package is verified at its source, copied into a staging
  directory below the root, verified again, and renamed into place; an upgrade
  moves the installed directory aside first and puts it back if the new one
  cannot take its place. `ext_pledge_store_install_archive` verifies a digest-pinned
  zip, tar.gz or tar archive and installs or upgrades it under the store's bounds,
  recording an installation receipt (`id`, `revision`, `artifact_sha256`) readable
  with `ext_pledge_store_receipt`. The selected manifest is copied byte for byte at its
  original path. `EXT_PLEDGE_EXISTS` is
  an install over an installed id, `EXT_PLEDGE_NOT_FOUND` an id that is not installed,
  `EXT_PLEDGE_MISSING` a source, manifest or artifact that is not there (the file layer's
  reads give it for a name that does not exist and `EXT_PLEDGE_IO` for anything else),
  `EXT_PLEDGE_MISMATCH` an upgrade that changes the id or contracts or an artifact that
  differs from its digest, and `EXT_PLEDGE_INVALID` anything that is not a valid package,
  id or directory. The limits (one artifact, one tree's files and bytes) default
  to the Go store's. A store serializes its own calls; several processes mutating
  one root are the application's to serialize. It makes no trust decision.
- `ext_pledge_store_list`, `ext_pledge_store_verify`, `ext_pledge_store_list_unverified`: whole-root
  reports as JSON. `list` verifies every package and fails closed on the first
  entry that is not a package directory or does not verify; `verify` checks every
  entry and reports each one's status, so a caller can show everything that is
  wrong; `list_unverified` reads only the manifests (no artifact is read or
  hashed, so what it returns is not trusted) and reports the entries it could not
  read separately. A staging directory (a leading ".") is skipped and a missing
  root is empty.
- `ext_pledge_store_resolve_entrypoint`: entrypoint resolution (the Go store's
  `ResolveEntrypoint`, "discovery"). It reads and verifies the whole package,
  requires that it serves the exact contract name and version, compares its
  directory digest with the digest the caller reviewed (an empty or changed one
  is `EXT_PLEDGE_DENIED`, so nothing is selected without a trust decision) and then
  selects, among the `argv` entrypoints that list the protocol and are not named
  for another operating system, the one whose artifact fits the platform best
  (2 for an artifact that names an `os`, 1 for an `arch`, 2 for a ".`<os>`"
  entrypoint name; the first in manifest order wins a tie). `os` and `arch` are
  Go's `runtime.GOOS` and `runtime.GOARCH` names, and `NULL` takes those of the
  platform the engine was built for. It answers `{"name","artifact","path",
  "digest"}`; `EXT_PLEDGE_UNSUPPORTED` means no served contract or no compatible
  entrypoint.
- `ext_pledge_layered_open`, `ext_pledge_layered_close`, `ext_pledge_layered_load`, `ext_pledge_layered_list`,
  `ext_pledge_layered_verify`, `ext_pledge_layered_list_unverified`: a read-only view over
  several roots in priority order, such as a user root before a system root. An
  id is served from the first root that holds it and a shadowed copy is never
  read. A damaged winning copy fails closed instead of falling back to a lower
  one, and an entry that is not a package in any root fails `list`. The view
  never writes and has no default roots; a repeated root (compared as a cleaned
  path), an empty one or none at all is `EXT_PLEDGE_INVALID`.
- `ext_pledge_trust_state_of`, `ext_pledge_trust_record`, `ext_pledge_trust_revoke`: persist scoped
  reviews of exact package digests in a caller-selected trust file. The host
  serializes writers and protects the file's parent directory; installation
  does not grant trust.
- `ext_pledge_grant_state_of`, `ext_pledge_grant_record`, `ext_pledge_grant_revoke`,
  `ext_pledge_grant_list`: persist and query elevation grant records
  (`ext.grants/v1`) bound to a package ID, operation, and exact 32-byte sealed
  package digest. A changed digest invalidates the grant (`EXT_PLEDGE_GRANT_CHANGED`);
  a grant never constrains arguments or substitutes for package trust.

POSIX filesystem functions use descriptor-relative opens. Windows functions
validate opened paths and reject reparse points. Both reject links and special
files. Directory traversal is bounded to 1024 nested levels,
and one directory digest to 250,000 files (the Go store's default `MaxTreeFiles`)
and 64 MiB of path text; beyond either it fails with `EXT_PLEDGE_INVALID` instead of
holding every path in memory. The Go store applies its own configurable limits
first, and `plugin.DirectoryDigest` in the engine module does not cap the count.
Applications must protect reviewed content against concurrent writes and
separately establish publisher trust. Neither function launches code.

## Resource engines

`ext_pledge_instance.h` manages configuration revisions, raw-byte digests, replacement,
leases and bounded capacity. Retired values remain alive until their leases are
released. Factory and cleanup callbacks execute outside locks. Close stops
admission permanently, cancels factory lifetimes and waits within the supplied
call budget; a timed-out close can be retried. Callback code and user data must
remain loaded until destroy succeeds.

`ext_pledge_stream.h` supplies a bounded pull-stream lifecycle. Applications supply the
authenticated scope; the engine enforces scope matching, random IDs, monotonic
sequence numbers, serialized reads, item/byte limits, capacity and maximum age.
Close can run concurrently with read and must unblock it. `release` runs only
after close and all readers have joined. A stream's lifetime is independent of
the successful open invocation. These callbacks are cooperative native code,
not an isolation boundary.

The same header has `ext_pledge_event_streams`, the addon's side of `ext.stream/v2`
([ADR](../../docs/adr-event-streams.md)). `ext_pledge_event_streams_call` answers one operation from its
JSON payload, and `ext_pledge_event_stream_error` names a failure's wire code. The work behind a stream
is a writer, on a thread of its own, or a reader, called while the host reads. Items stay until the host
acknowledges them; at the limit a writer waits and nothing is dropped. The set starts no threads, and a
stream does not expire: it counts against `capacity` until it is closed. The cases every implementation
runs are in `testdata/v1/stream-cases.json`.

The host's side is the described `stream` object, opened over a `host` handle:
`{"object":"stream","host":H,"parameters":...}` for a new stream, or `"id"` with `after` and `input` to
carry on with one opened before. After `start`, `read` gives the items in order or fails with `protocol`
when one is missing. Store what it gave, `ack` the last item stored, and keep `position` to open the
stream again. `send`, `stop` and `close` work while a read waits. When the guest's
descriptor declares `ready` of `ext.stream.signal/v2`, a waiting read sleeps until the guest signals. The
engine answers that call itself, so it raises no event and runs no hook, and a host that offers no
services has it too. Otherwise the wait is passed to the guest, and a send can be delayed by that long.
`ext_pledge_host_open_stream` opens the same object over a host made with `ext_pledge_host_create`. A guest call that runs past `call_timeout_ms` closes the
session, as any call does.

## Bindings

- Go: `cengine/pledge` (`Library.EngineCall`, `EngineValue`, the package, digest and sealing
  helpers) over any driver; the instance and stream managers are not bound in Go since the direct
  cgo binding was removed (2026-12-17).
- Rust: `ext_io::engine` in `pkg/ext-rust` (feature `engine`), which binds every library of the
  engine through the shared interface and its description; the services are `Library::call`.
- Zig: `ext_pledge_engine` in `pkg/ext-zig/engine`, with host/guest/service wrappers
  and the complete header-generated FFI.
- Node: `loadEngine` in `pkg/ext-ts/engine`, with asynchronous host/guest
  callbacks, cancellation, pure JSON services, `Instances`, `Streams`,
  `PackageStore`, `LayeredPackageStore`, `PackageWriter`, `directoryDigest`,
  and `verifyArtifacts`.

See `docs/plugin-engine-parity.md` for engine parity across bindings.

## Native routing through the described host

A described `host` may include `routes`, a nonempty array of at most 256
`{contract:{name,version},operation,target:<host handle>}` entries. Each entry
forwards that declared reverse operation unchanged to an already-started target
host through the native registry. The source must declare the reverse operation;
the target must offer that exact contract and operation. Duplicate operations
fail with `exists`. Different operations of one contract may use different
targets. No name-based fallback occurs.

`reverse_authorize` remains an application event and defaults to denial when
unhandled. Forward authorization still runs on the target. Routed calls do not
raise a `reverse` handling event: the C registry carries the remaining deadline,
cancellation and public response across the call. Optional `services` settings
still bound time, payload size and concurrency. Routes neither load packages nor
grant trust; applications supply already-reviewed host handles.

The source pins target storage until the source is destroyed. Closing a target
handle still shuts it down immediately and subsequent forwarding reports
`reverse_unavailable`; it does not leave a dangling reference. Closing the source
destroys its session and registry before releasing its target references. Targets
must already exist, so these ownership references cannot form cycles.

`package.routes` compiles route candidates from
`{packages:[Manifest],os,arch,consumer:Identity}`. It resolves the complete graph
for the explicit target, finds the exact consumer identity, then returns
`[{contract,operation,provider:Identity}]` for its resolved requirements that
also appear in its reverse declarations. Admission-only requirements and
host-provided reverse operations without package requirements are not routes.
Overlapping requirements selecting the same provider are deduplicated; different
providers for the same operation are ambiguous. Distinct operations may select
different providers of one contract. Invalid inactive declarations still fail.
Shared cases are in `testdata/v1/routing-cases.json`.

This service creates no hosts and grants no authority. The application selects
the candidates it permits, verifies their packages and trust, opens providers,
and maps each full provider identity to a reviewed host handle before supplying
`routes` to the source. It must still authorize each reverse call.

## Catalog indexes

`catalog.validate` accepts the existing artifact index object:
`{"format_version":1,"name":"example/tools","packages":{"linux/amd64":{"url":"tools.zip","sha256":"<64 hexadecimal characters>"}}}`.
It returns the validated index. It permits 1–256 target entries, each an exact
`os/arch` token pair, URLs of 1–4096 bytes without whitespace/control bytes, and
SHA-256 pins. Unknown fields are invalid. Package names follow the identity ID
vocabulary. The caller bounds the encoded document and enforces URL transport,
origin, authentication and relative-path policy before downloading.

`catalog.select` takes `{"index":<index>,"target":"linux/amd64"}` and returns
that target's `{url,sha256}`; an absent target returns `not_found`, malformed
input `invalid`. Neither operation downloads, installs, resolves runtime
providers or grants trust. Shared cases are `testdata/v1/catalog-cases.json`.

## Bundle planning

`bundle.plan` takes `{apiVersion:"ext.bundle/v1",target:"os/arch",packages:[{manifest:<sealed package manifest>,archive:{source:<location>,sha256:<pin>}}]}`.
It validates 1–256 selections, one revision per package ID, archive source text
and pins, then returns the existing `package.resolve` `{order,bindings}` result.
The complete dependency graph must be present. It does not download, install,
interpret native library interfaces or grant trust. Unknown fields are rejected.
Target and location policy at installation time belong to the caller. Shared
cases are in `testdata/v1/bundle-cases.json`; see [bundle workflow](../../docs/bundles.md).

## Resource discovery request validation

`resource.request.validate` accepts `{"operation":"list|inspect","request":{...}}`
and returns the request unchanged. It validates `ext.resource/v1` request shape
only; it does not discover, invoke or authorize a provider. Unknown operations
return `unsupported`; malformed envelopes and requests return `invalid`.

A list request permits only:

- `type`: optional nonempty contract-style token (maximum 256 bytes).
- `limit`: optional integer from 1 through 100. Omission leaves the provider's
  bounded default in effect; the validator does not insert a default.
- `cursor`: optional nonempty opaque string, at most 4096 UTF-8 bytes, without
  ASCII controls or DEL. Explicit null and empty values are invalid; omit it
  for the first page.

An inspect request requires exactly `resource`, containing `provider` (the
ordinary identity, requiring ID and revision), `type` (the same token rule) and
`id` (opaque, nonempty, at most 1024 UTF-8 bytes without ASCII controls or DEL).
The ID is neither interpreted as a filesystem path nor treated as authority.
Provider version follows the existing identity's optional-version rule.

The shared `testdata/v1/resource-cases.json` fixtures cover these boundaries.
Response validation is described below. Live authorization, continuation-token
lifecycle and domain-error mappings remain separate work.

## Resource discovery response validation

`resource.response.validate` accepts
`{"operation":"list|inspect","provider":identity,"request":{...},"response":{...}}`.
The host supplies the selected provider identity independently of the response.
The service validates the original request first and returns the response
unchanged. Shape/bounds/duplicate errors are `invalid`; a different provider,
revision, resource or requested type is `mismatch`. Unknown operations are
`unsupported`. These are validation results, not permission grants.

A list response is `{"items":[resource-reference,...],"next":"optional-token"}`.
It has at most the requested limit (100 when omitted), no duplicate references,
and every reference has the selected provider identity and requested type, if
filtered. Omit `next` at the end: explicit null or empty is invalid. A continuing
page must contain an item and must not repeat the request cursor. This checks
one page only: the provider remains responsible for snapshot consistency,
authorization, token expiry and avoiding duplicates across pages.

An inspect response contains exactly `resource` and `operations`. Its resource
must equal the requested reference and match the selected provider. Operations
is an array of 0–64 entries, each containing exactly `contract` (name/version),
`operation`, `input` and `output`. Contract/operation pairs are unique. Input
and output use the engine's existing inline schema vocabulary, with depth 16
and a shared 1024-node budget for the entire response. No external schema lookup
or provider-specific dispatch is needed. Before calling one of these operations,
a host must still check the live provider descriptor and its own authorization
policy; this validator does neither.

Successful responses have no arbitrary metadata extension in v1. Domain failures
use the existing plugin response error envelope rather than embedding an error
in these success payloads. The detailed domain mapping remains consumer-owned.

## Native job envelopes in bundles

`bundle.plan` accepts an optional `native` array of up to 64 jobs. Each job has
`citation` (an object identifying `ext.library.citation/v1`), `drivers` (1–3
distinct names among cgo, c2go and purego), `dir` (a portable relative path),
and optional `package`. A bundle may have an empty `packages` array when it
has native jobs. The service still returns the package dependency plan.

The C service validates this envelope only. Full citation validation, native
target/driver resolution, generated language package naming and destination
overlap checks belong to the existing native-library layer and CLI composition.
The CLI completes those checks before reporting a plan. No native archive is
loaded, fetched or executed by this service.

## Resource discovery errors

`resource.error.validate` accepts `{"operation":"list|inspect","request":{...},"error":{...}}`.
It validates the request and the existing plugin remote-error envelope, returning
the error unchanged. The envelope's message and retry-hint bounds still apply;
messages are untrusted diagnostics. No error grants authority or triggers a retry.

| Code | Discovery meaning |
| --- | --- |
| `invalid` | Request parameters are invalid for this provider. |
| `not_found` | The requested resource no longer exists or is not exposed. |
| `denied` | The caller lacks permission for this discovery operation. |
| `unsupported` | The discovery operation or requested resource type is unsupported. |
| `mismatch` | A reference or continuation context does not match this request. |
| `expired` | A supplied list cursor has expired; only valid on list requests with a cursor. |
| `closed` | The provider's discovery session is closed. |
| `canceled` | The operation was canceled. |
| `timeout` | The operation exceeded its deadline. |
| `capacity` | The provider cannot admit more work. |
| `io` | Discovery failed due to an I/O error. |
| `operation_failed` | An otherwise unclassified discovery failure. |

Unknown categories and malformed envelopes return `invalid`. Providers may use
`not_found` instead of revealing whether an inaccessible resource exists. These
categories describe discovery only: a database key missing, unavailable codec,
or backend mismatch belongs to the database operation's domain contract. The
engine does not infer those mappings from a provider name or error text.

## Resource operation selection and call validation

`resource.operation.select` accepts `{descriptor, inspection, requirement}`.
`requirement` contains `{resource, contract, operation}`. It validates the
inspection's complete operation list and schemas, matches the exact resource
reference and provider identity, and requires the requested contract operation
in both the inspection and provider descriptor. It returns the inspected
operation (including its schemas). Missing declarations return `not_found`,
identity/reference disagreement returns `mismatch`, and malformed declarations
return `invalid`. Selection never authorizes or invokes an operation.

`resource.call.validate` accepts `{selection, payload}`, where `selection` is
the input above. It repeats selection and validates the payload against the resource operation's input schema. Provider
descriptors establish operation availability; they do not contain schemas. It
returns the payload unchanged. An explicit JSON null payload
is permitted only when the applicable schemas accept null; omitting payload is
invalid.

These are pure validation services. The consuming application's domain contract
must bind the resource reference to the actual operation, authorize that resource
and action, and validate its result. Ext does not inject a resource ID into an
arbitrary payload or infer an operation from a resource type. A validated
inspection is a live observation, not a durable grant: the provider must enforce
resource existence and authority again during invocation. The CLI resource call uses an explicit `{resource, input}` payload envelope;
see the resource discovery design for its invocation and authority rules.

`resource.call.request.validate` checks the CLI call request
`{resource, contract, operation, input}` before provider launch and returns it
unchanged. Every field is required, input may be any JSON value, and extra fields
are invalid. This structural validation does not authorize a call.

`resource.result.validate` accepts `{selection, payload}` like call validation,
but checks the selected resource operation's output schema. It returns the
validated success payload unchanged. Domain errors use the plugin error envelope
and are validated by the host protocol, not as success payloads or discovery errors.

## Cooperating package writers

The described `package_writer` object opens with `{root: "<ext-home>"}` and holds
`root/.package-write.lock` exclusively until close. It creates the home if
needed. A competing C or CLI writer receives `exists`; no waiting, timeout,
owner inference or stale-lock stealing occurs. The object has no call operations.
Close checks directory identity, removes only that empty directory, and reports
`mismatch` if another directory replaced it. A failed close still consumes the
handle and leaves the replacement intact. Process loss leaves a stale lock;
recover it only after establishing that the prior writer stopped.

The portable store also exposes `ext_pledge_store_writer_acquire`,
`ext_pledge_store_writer_release` and `ext_pledge_store_writer_free`. These use
exactly the same lock and ship wherever the store does, including mobile SDKs
without the process host. Release is idempotent; free releases if needed and
consumes the pointer. Calls on one pointer must be serialized. The described
object delegates to this API. Language bindings must reject embedded NULs before
passing paths to the C-string API.

Hold this handle across dependency planning, package publication and approval
changes, then close it. Store/trust APIs deliberately do not acquire it implicitly:
a caller can perform several operations under one writer without recursive
locking. The directory convention interoperates with the CLI and CTX locks.
It coordinates cooperating processes, not hostile writers; the application must
protect the home and its ancestors from unrelated mutation. Callers which ignore
the protocol still bypass it. This object is implemented by the native C host
library, so described-interface hosts in any language can use it without a new
language-specific lock implementation.

### Reviewed package snapshots

The described `store` object exposes `snapshot {source, id, reviewed_digest}`;
`ext_pledge_store_snapshot` is the portable C equivalent. The receiver is the
private destination store. The source must be a verified package directory with
the requested ID and the exact lowercase SHA-256 directory digest reviewed by
the caller. Existing destination IDs are never replaced.

The store copies the declared artifacts under its usual bounds, preserves
executable bits, verifies the staged package and compares its directory digest
to the reviewed digest before publication. A review mismatch is `denied`; an ID
or copied-content mismatch is `mismatch`; an existing destination is `exists`.
Invalid IDs or malformed digest strings are `invalid`. No trust record or
installation receipt is created. The result is the copied manifest.

The caller must own a private destination, coordinate source review and copying
with the package writer, and remove the destination after its consumers finish.
The copy is independent of later source changes; it is not filesystem-enforced
immutable storage. Snapshotting does not grant authority, choose dependencies,
copy approvals or manage child processes. Consumers must separately approve and
snapshot every package they intend to execute. Nested command and adapter
adoption remains application work.

## Ext graph projection

`package.graph {packages, os, arch}` resolves the manifests for the explicit
target and returns `{schema, transaction}` in the Ext graph data model. Pass
these unchanged to a graph store's `register` and `apply` if persistence is
wanted. The libraries remain independent. Projection grants no authority and
does not launch or install anything. Missing/ambiguous dependencies and invalid
manifests retain the resolver's errors.

The `ext.package` namespace contains `ext.package/package` vertices and
`ext.package/requires` edges. See [the contract and reconciliation limits](../../docs/adr-ext-graph.md).

`package.execution {packages, os, arch, root, max_hosts?}` compiles a routed
execution plan. `root` contains the exact `identity` and selected `contract`.
The optional host limit defaults to 128 and must be 1–1024. The result contains
`nodes` (identity, contract and routes), `order` (provider-first indices into
nodes), and `root` (the root node index). Nodes are unique by full identity and
contract; repeated routes to that pair share a node. Only providers reachable
through declared reverse routes are scheduled. All supplied package requirements
must resolve. No package is reviewed, copied, started or authorized by planning.

## Execution graph object

The described `execution_graph` object owns process hosts and private snapshots;
its `plan` is the `package.execution` result. Unlike the pure services above,
`start` verifies and copies reviewed packages and launches hosts. `call` invokes
its root; `close` shuts down the entire graph and removes owned copies after
active native calls finish. See [configuration, policy and lifetime](../../docs/adr-ext-graph.md#c-execution-lifecycle).

`execution_graph.observe` returns the complete ready session set and child PID
locators. `snapshot` correlates that set with caller-supplied process identity
references and emits a schema/transaction for a dedicated namespace, with
session/package/process links and routed session edges. See
[Ext graph](../../docs/adr-ext-graph.md#live-sessions-and-reconciliation) for
ownership, correlation and reconciliation requirements.

### Packages contributed by another host

Package manifests use `ext.io/v1`, `kind: "package"`, and top-level `identity`,
`contracts` and optional `reverse`. They do not embed a runtime descriptor.
Runtime frames and descriptors use `ext.io.pc/v1`; the initial operation is
`session.hello`. The two versions evolve independently.

Each execution-graph package row contains `manifest` and exactly one of:

- `directory`: local artifacts, copied and verified before execution. A row's
  `layout.manifest_path` can override the graph's selected manifest filename.
- `binding: {"host": "peer-host", "digest": "<64 lowercase hex characters>"}`:
  a provider supplied by the caller through transport events. No directory,
  artifacts, entrypoint or `temp_root` is needed for an entirely external graph.

The binding is caller-supplied execution configuration, never manifest authority.
The caller must review its digest and supply the same digest to `start.reviews`.
Ext verifies the runtime descriptor against the manifest-derived descriptor.
Transport events carry `identity` and `request`; the supplying host answers
`backend_connect` and `backend_invoke`. The contributing host owns cleanup of
its externally managed provider when the graph closes.
The caller owns the external provider's integrity, authorization and transport.

External observations contain `binding` and `pid: null`. Their snapshot process
reference must be `null`; their sessions retain package and route edges without
fabricated local process vertices. Local nodes still require correlated process
references. Filenames are host-selected; neither the schema nor the graph probes
for conventional filenames. Explicit legacy fallback layouts remain caller policy.

## Mobile handoff envelopes, peer bindings, and selection

Five pure validation and selection services support mobile app-to-app peers
([ADR](../../docs/adr-mobile-peers.md)) without invoking cryptography, OS APIs,
or network transports. Shared cases are in `testdata/v1/mobile-peer-cases.json`.

- `handoff.outer.validate`: validates `{envelope, policy?}` for Universal Link /
  App Link fragment envelopes (`v: 1`, `kind` in `request`/`response`/`pair`,
  `id`, URL-safe `nonce`, `expiresAt`, optional `callback` required for `request`
  and `pair`, 87-char unpadded base64url uncompressed P-256 `senderPub` and
  `epk`, `ciphertext`, DER `sig`). Total compact JSON size is bounded by
  `policy.maxBytes` (`256..32768`, default `32768`). Non-`https://` callbacks
  return `denied`; malformed callbacks return `invalid`; expired envelopes
  return `expired`; lifetimes beyond `policy.maxLifetimeMilliseconds`
  (default `60000`, cap `300000`) return `invalid`.
- `handoff.request.validate`: validates `{descriptor?, request, policy?}` for
  the decrypted request (`version: 1`, `id`, `nonce`, `expiresAt`, `caller`,
  `target`, `payload`). Validates `payload` against `descriptor` when provided
  or as a bare `ext.io.pc/v1` request otherwise, enforces correlation with `id`
  and `target` (`mismatch`), non-HTTPS caller callback denial (`denied`), and
  expiry (`expired`).
- `handoff.response.validate`: validates `{response, requestID, nonce,
  expectedDescriptorDigest?, policy?}` for the decrypted response, enforcing
  `ext_response` validity, correlation with `requestID`, `nonce`, and optional
  `expectedDescriptorDigest` (`mismatch`), and expiry (`expired`).
- `mobile.peer.binding.validate`: validates durable `MobilePeerBinding` records
  for `android_binder`, `universal_link`, `ios_app_group` (compact
  `socketRelDir` of at most 8 safe characters), `paired_session` (validated with
  `ext_endpoint_check`, so non-loopback returns `denied`), and `wasm_local`,
  with optional `introducedBy` identity provenance.
- `mobile.peer.select`: validates every candidate and selects the unique
  highest-precedence candidate matching `requirement` and `policy`
  (`preferredTransports`, `allowForegroundSwitch`, `requireStreaming`,
  `allowedBoundaries`). Default precedence is
  `android_binder`, `ios_app_group`, `paired_session`, `universal_link`,
  `wasm_local`. Returns `not_found`, `denied`, `ambiguous`, or `invalid`
  when no unique permitted candidate exists.
  A record a directory introduced (`introducedBy`) never stands in for one
  the consumer made first-hand. Records are compared per transport kind,
  since pins are: for one identity and kind, an introduced record equal to
  a first-hand or earlier one is skipped, one whose pins differ from the
  first-hand one's is `mismatch` (whatever the policy would choose), and two
  directories introducing different pins are `ambiguous`. A record of
  another kind is another route to the peer.
- `peer.directory.request.validate`: validates an `ext.peer.directory/v1`
  `list` request (`tests/fixtures/peer/directory/v1`): optional `contract`,
  `operation` (which needs `contract`), `identity`, `transports` (1..5
  distinct kinds) and `limit` (1..64), and no other field. Its 4 KiB bound
  is on the bytes a directory receives, which the SDKs' directories check
  (`too_large`).
- `peer.directory.answer`: the directory's side. Validates every record it
  holds (at most 1024), keeps those that meet the request's filter, up to
  `limit` and, when `maxBytes` (128 bytes to the frame limit) is given, as
  many as fit in that many bytes of the answer, and introduces each one in
  the directory's own name: `introducedBy` becomes `directory`. Returns
  `{bindings, truncated}`, with `truncated` true when more matched.
- `peer.directory.result.check`: the consumer's side, steps 1 to 3 of
  `docs/peer-directory.md` over the whole answer. `directory` is the
  identity of the consumer's own binding to the directory. Every record
  must be a valid binding that carries `introducedBy`, and there may be no
  more than the limit (`invalid`); each must be introduced in that
  directory's name and meet the filter (`mismatch`).

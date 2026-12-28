# Shared peer cases

[`peer-cases.json`](peer-cases.json) tests the same peer behavior in every
binding. The runner executes every ordered pair of drivers, with one process
per actor and a fresh file ledger per case. A driver can act as publisher,
consumer, or both at the same time.

Build the C pledge and ledger libraries with their shared-library options,
then set `EXT_PLEDGE_LIBRARY` and `EXT_LEDGER_LIBRARY` to their absolute
paths. From the repository root, build the Go reference driver and run the suite.

```sh
go build -o /tmp/ext-peer-go ./tests/crosslang/testdata/peer-driver
python3 scripts/check-peer-cases.py --cases lib/pledge/testdata/v1/peer-cases.json \
  --driver go /tmp/ext-peer-go
```

Add one `--driver NAME /path/to/executable` for each additional binding.
The runner tests it in both roles against each supplied driver, including itself.
Run on a system with the same-user Unix socket transport.
Use `--reference go` to exercise the two directions against Go and each
binding against itself. Independent cases can run concurrently with `--jobs`.

An SDK can also participate through `--sdk NAME /path/to/bridge`. The shared
controller then owns the fixture policy and call sequence. The bridge calls
the binding's peer API and returns the native result or error without
reimplementing discovery or authorization.

Each bridge reads a request per JSON line containing `method` (`open`,
`start`, `status`, `events`, `answer`, `stop`, or `close`), a process-local
object `name`, and the method's `input` object. For `open`, the input is the
peer configuration. On success the reply is `{"status":"ok","result":...}`.
For a native failure, reply with its status name and an optional diagnostic.
The Python SDK uses the same controller directly by supplying
`tests/crosslang/testdata/peer-sdk/driver.py` as a `--driver`.

## Swift on macOS

Build the two Apple frameworks from the checkout. The macOS runner builds
the Go driver, the [Swift bridge](../../../../tests/crosslang/testdata/peer-swift)
and the shared libraries, then runs all four ordered Swift and Go pairings.

```sh
scripts/ext-darwin-xcframework.sh --platform macos
scripts/ext-darwin-ledger-xcframework.sh --platform macos
scripts/peer-cases-macos.sh --jobs 4
```

The `runtime/swift` CI job runs the same 32 checks. Append more `--sdk` or
`--driver` arguments to expand the matrix. Swift uses the C engine linked
into `ExtPluginPeer`. The bridge forwards the controller's operations to
`LivePeer`, while the shared controller answers `peer_directory` events against
the shared file ledger. The Swift package tests also exercise `PeerHost` with
its statically linked ledger.

## Driver protocol

Each driver takes the ledger's absolute path as its only argument. It reads
the fixture's complete Ext descriptor from `EXT_PEER_CASE_DESCRIPTOR` and
uses the selected binding to implement the commands below. It reads one
JSON request per line on stdin and returns exactly one JSON response per
line on stdout. A reply includes `status`, an optional `result`, and an
optional `diagnostic`. The transport and lifecycle come from the binding
under test. The driver's test policy denies the publisher operation
`blocked` and echoes the original JSON payload for admitted operations.

| Command | Driver behavior |
| --- | --- |
| `publish` | Publish the fixture descriptor as `name`, return the Ext session reference in `result.session`. |
| `discover` | Verify the exact identity, contract, and optional operation. Default identity and contract come from the fixture descriptor. |
| `connect` | Open a verified session as `name`, optionally pin a `session`, and admit only `allowedOperations`. |
| `call` | Invoke `operation` with `payload` on session `name`. Return the operation's result. |
| `detach` | Close session `name`. Later calls on it return `closed`. |
| `withdraw` | Withdraw publication `name`. |

`review: "deny"` denies review through the policy of the actor that sends
the command.
`review: "mismatched"` pins a descriptor whose first operation advertises
a different surface. Omitting `review` pins the fixture descriptor.
The runner substitutes the earlier publication's returned `session` for
a fixture's `sessionFrom` field. It also handles `crash` and `wait` so
drivers need no special process-loss behavior.

## Verification

The full macOS matrix passed all 968 checks. It ran eight cases for each
of 121 ordered pairings across Go, Swift, Rust, Zig, Node.js, Python,
Ruby, PHP, Lua, .NET, and desktop Java. Swift participated in 168 checks,
including both roles against each of the other ten SDKs. The cases cover
exact identity and descriptor review, publisher and consumer admission,
ambiguous selection, detach, withdrawal, process-loss expiry, and a host
publishing and consuming at the same time.

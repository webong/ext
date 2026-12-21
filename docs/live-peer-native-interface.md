# Native live-peer interface

Implementation contract for the live-peer migration. The existing described
`ext_pledge_open/call/close` ABI remains the binding boundary. No foreign-language
callback runs on a native worker thread: bindings drain `events` and supply
`answer` on their own runtime thread.

## Object

`peer` has `mode: "server"`, `mode: "client"`, or `mode: "directory"`. Transport uses same-user Unix-domain sockets on macOS and Linux and local named
pipes on Windows. Other platforms return `unsupported`.

A server configuration contains `namespace`, optional `session_id`, and
`descriptor`. The descriptor declares exactly one contract and no reverse
contracts. C creates a private local endpoint and generates a session ID
when absent. A client configuration contains `advertisement` (session, socket,
descriptor) and its ledger `binding_digest`.

The directory of live peers is the caller's: every mode raises `peer_directory`
events (`{operation, input}`) for `peer_list`, `peer_publish`, and
`peer_withdraw`, and the caller answers each event with that operation's result
or structured error. C owns registration encoding, timing, immutable binding
checks and expiry; it never loads or names any directory library.

Directory `start` accepts `operation: "list" | "select"`; select requires
`selection: {identity, contract}` with optional exact `session` and `operation`.
The result is an advertisement (or array) with `binding_digest`. Ambiguity fails.

Operations:

- `start`: server begins publication; client begins one exchange, with
  `operation: "descriptor" | "call"`, optional `request`, and `timeout_ms`.
  Returns without waiting for host events. Each client/directory object performs one exchange; independent objects run concurrently.
- `status`: returns `state` (`idle`, `starting`, `ready`, `running`, `done`,
  `stopping`, `closed`, `failed`), optional `advertisement`, and terminal
  `code`/`result`. Ready means the socket and initial ledger lease are usable.
- `events` / `answer`: the existing library event envelope and reply format.
- `stop`: cancels new work and starts orderly shutdown. Continue draining events
  until closed; server shutdown withdraws its registration and closes its socket.
- `close` (ABI): releases the handle and joins native workers. Bindings normally
  stop and drain first. A forced close may leave an expiring ledger lease, but
  never leaves a live listener or runnable callback behind.

## Events and ownership

- `peer_directory`: `{operation, input}` forwards to the caller's directory
  (`peer_list`, `peer_publish`, or `peer_withdraw`, for example a `lib/ledger`
  file store). The host owns the directory; C controls registration contents,
  timing, immutable binding checks and expiry. Bindings return the directory
  operation's JSON result (or structured error), not a policy decision.
- `peer_review`: the advertised descriptor/session, checked before a handshake
  or invocation. The host rechecks its approval; a missing/failed answer denies.
- `peer_invoke`: `{request, timeout_ms, deadline_ms}` with a validated request and the remaining
  bounded execution allowance. `deadline_ms` is an absolute Unix millisecond
  deadline; hosts reject expired events and cap dispatch to this deadline. The host authorizes it before dispatching
  to its application or execution graph, returning the response envelope.
- `peer_renew`: publication health check before renewal. The host may deny when
  its application/execution graph can no longer serve.

C owns endpoint creation/removal, same-user credentials on both ends, endpoint
permissions, bounded framing, request/response validation, deadlines, connection
cancellation, lease renewal, stale-binding rejection and graceful withdrawal.
Hosts own ledger location, provider selection, trust review and action policy.

## Wire and bounds

The C runtime implements local HTTP POST `/descriptor` and `/call` with the
`Ext-Peer-Session` header. There are no redirects, compression, keepalive or
remote-network fallback.
Headers and bodies are bounded; bodies use Ext's frame limit. Publication lease
is three seconds, renewed once per second. Calls retain the existing five-second
execution bound and bounded transport margin. Registry pinning and same-user
credentials are required independently of host authorization. On Windows the
advertisement's `socket` field holds a `\\.\pipe\ext-peer-…` name. C creates it
with a random name, restricts its DACL to the current user, rejects remote
clients, checks the connecting process's user SID, and checks the opened pipe's
owner SID before client traffic.

Acceptance must cover a Go CLI provider and a separately embedded host,
revocation, denied calls, stale sessions, expiry after process loss, concurrent
calls, cancellation, listener cleanup and interoperability with the existing wire.

## Validation

Run `scripts/live-peer-acceptance.sh` on macOS or Linux. It builds the two C
libraries and requires the peer binding, separately running embedded Go host,
and Go CLI acceptance tests to pass; a skipped required test fails the check.
The package acceptance gate runs these cases too. No adapters are downloaded.

On macOS, [build the Apple frameworks and run the shared cases](../lib/pledge/testdata/v1/peer-cases.md#swift-on-macos)
to exercise Swift as both publisher and consumer. `ExtPluginPeer.LivePeer`
binds the described object in the macOS engine archive. `PeerHost` uses that
same binding with the statically linked ledger and Swift authorization closures.

Every event uses `answer: "result"`: successful review/renewal is
`{ticket, payload: null}`; rejection is `{ticket, error: {code: "denied",
message: "..."}}`. The boolean `allow` envelope is not used for peer objects.

Cancellation detaches a client immediately. A provider callback already
dispatched is bounded by its native deadline; callbacks must honor that deadline
and their publication cancellation context. Provider stop rejects new exchanges,
joins native connection workers, withdraws the lease and removes its endpoint.

The c2go translation currently translates the core/typed host subset, not the
described object ABI. This peer object is served by native library drivers; no
new translated peer implementation or Go transport fallback is introduced.

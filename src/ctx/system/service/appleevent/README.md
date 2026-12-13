# Typed Apple Event commands

`system.apple-event/v1` exposes only commands registered by an application owner.
The macOS implementation ships as `ExtAppleEventPeer` in the Ext Apple SDK; it
uses `ExtSystem.SystemAppleEvent` and the existing C-backed `ExtPluginPeer` host.
This Go package contains the client wire records. It implements no native calls.

## Register and publish

The owner resolves a running application with `SystemAppleEvent.target`, which
pins its bundle identifier, PID and launch time. Register a command ID, its
native four-character event class/ID, a fixed mapping of argument names to native
keywords and scalar types, a reply type, byte ceilings and a timeout. Resolving
an ambiguous bundle ID fails. Invocation never starts an application.

`AppleEventCommandHost.makeService` requires transport admission. Its separate
`approve` callback receives the typed command, selected target and arguments for
every valid invocation. The callback must throw to deny. Publish the service
with `PeerHost`, or serve it over an authenticated app-owned connection. Peer
identity names the service; the embedding transport authenticates the caller.

## Operations

- `commands.describe` takes `{}` and returns `{"commands":[...]}`. Each command
  reports `id`, opaque `handle`, `target` (`bundleIdentifier`,
  `processIdentifier`, `launchMilliseconds`), typed `arguments`, `replyType`,
  `maxArgumentBytes`, `maxReplyBytes` and `timeoutMilliseconds`.
- `command.invoke` takes `{"command":"echo","handle":"...","arguments":
  {"text":{"type":"string","value":"hello"}}}` and returns a typed value,
  for example `{"type":"string","value":"reply"}`. Every configured argument
  is required, with no extra arguments or payload fields. Native targets, event
  classes, IDs and keywords are never accepted from the caller.

Scalar types are `string`, `boolean`, `integer` (signed 32-bit) and `number`
(finite IEEE 754). `none` is a reply only and omits the `value` member. Shared
values are pinned in `tests/fixtures/system/appleevent/v1/values.json`, consumed
by Swift and Go. Other native reply descriptor types fail as `unsupported`.

There are at most 64 registered commands and 64 arguments per command. Argument
and reply ceilings are positive and at most 1 MiB. The argument ceiling applies
to the receiver's JSON-encoded argument object. The reply ceiling applies to the
native reply data and the returned typed JSON value. Native waits are capped
at the smaller of the call deadline and the command timeout (at most 5 seconds).

Replacement changes the handle. Unregister, close and replacement invalidate
pending approvals and work that has not begun native dispatch. An event already
sent cannot be undone. A timeout leaves its outcome unknown: the receiver may
have acted before its reply was lost. Hosts must not retry such actions blindly.
The selected process is rechecked immediately before addressing its PID; target
restart or disappearance returns `not_found`. These OS calls do not provide an
atomic process-generation-and-send primitive.

## Consent and errors

The sending app owns its macOS Automation entitlement, purpose string and consent
flow. Ext does not edit system privacy settings or grant consent. Consent denial
is `denied`; invalid arguments are `invalid`; an absent/restarted target is
`not_found`; a native timeout is `timeout`; oversized replies are `too_large`;
an unsupported reply or command is `unsupported`; other native failures are
`io`. A replaced registration is `stale`; a closed host is `closed`.
Native exception text, parameters and replies are not placed in diagnostics.

## Native acceptance

Run `EXT_SIGN_IDENTITY=<owner identity> scripts/appleevent-macos.sh` on an
interactive macOS host. It release-builds and signs two receiver apps, an entitled
publisher and a separately ad-hoc-signed publisher without the Automation entitlement. An independent Go
Ext host calls the Swift peer. The test checks a typed native reply, independent
owner and OS denial, target override rejection, bounds, native timeout, stale
replacement, detach, and a control app receiving zero events. The owner may be
asked to approve Automation from the fixture publisher to its dedicated receiver.
The script never selects an installed user application as a target.

Observed on 2026-12-13: macOS 15.7.8 (arm64), Swift 6.0.3, Go 1.26.4.
`EXT_SIGN_IDENTITY=<Apple Development identity> scripts/appleevent-macos.sh`
passed the signed release fixture in 1.10 seconds. The receiver observed exactly
three native events (the successful echo, oversized reply and timed-out command);
the control app observed zero. Owner denial, invalid target override, stale or
detached registrations, absent target and the separately ad-hoc-signed denied
sender delivered no additional events. The selected receiver stayed alive after
both owners detached, before the fixture explicitly stopped it for the
missing-target case. Four peer/fixture tests, two native decoding/error tests,
the shared Go values, architecture checks and CI planning checks also passed.
The interactive test is explicit; CI runs the deterministic shared cases without
requiring a signing identity or changing system consent.

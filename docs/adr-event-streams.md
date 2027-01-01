# ADR: event streams that lose nothing (`ext.stream/v2`)

Status: accepted on 2026-12-30 ([#412](https://github.com/webong/ext/issues/412)). The shared cases and
both sides in the C engine exist, and every language SDK has them; [Order](#order) says what comes next.

Two questions were settled on acceptance:

- **The host fetches; the addon only signals.** A signal says a stream has something to read and never
  carries an item ([2. The signal](#2-the-signal)). Pushing batches as reverse calls would leave out C
  ABI and Wasm ABI guests.
- **Keeping items across the addon's own restart is the addon's job** (`durable`, [4. Resume](#4-resume)).
  Ext keeps no journal, so it never manages stored data on an addon's behalf.

## Context

Builds, test runs, log followers, file watchers, downloads and devices produce events for a long
time. A host needs all of them in order, needs to send input or stop the work, and needs to carry on
after a restart.

Ext has three ways to move events today:

| Way | What it does | What it lacks |
| --- | --- | --- |
| Progress ([ADR](adr-plugin-reverse-progress-endpoints.md#progress)) | Events of the call in flight | Drops events above a rate limit, by design |
| Reverse calls ([ADR](adr-plugin-reverse-progress-endpoints.md#reverse-calls)) | The addon calls the host, and gets an answer | No numbering or resume. Not available to a C ABI or Wasm ABI guest |
| `ext.stream/v1` ([SDK guide](plugin-sdk.md#streams-and-host-services)) | The host opens a stream and pulls batches. Pulling is the backpressure, so nothing is dropped. Every guest SDK has it | The gaps below |

`ext.stream/v1` is the right base. It has four gaps:

1. **A failed read ends the stream.** The items may have been consumed, so a read cannot be repeated.
2. **There is no resume.** A new session cannot continue a stream.
3. **There is no input and no stop.** `close` abandons the stream and its remaining items.
4. **A waiting read blocks everything.** A process guest serves one call at a time. While a read
   waits for the next event, no other call reaches the guest, a stop included.

## Decision

**`ext.stream/v2` keeps v1's pull and adds positions, acknowledgement, input and stop. The addon may
signal that events are ready, but a signal never carries one.** Payloads are any JSON value, and ext
never reads them.

v1 rejects unknown fields, so this is a new version. A guest may serve both.

### 1. Operations

| Operation | Request | Response |
| --- | --- | --- |
| `open` | `parameters` | `id`, `lifetime` |
| `read` | `id`, `after`, `ack`, `limit`, `wait_ms` | `items` (each `seq` and `value`), `state`, `error` |
| `send` | `id`, `input`, `value` | `{}` |
| `stop` | `id` | `{}` |
| `close` | `id` | `{}` |

- **`seq`** starts at 1 and rises by 1 with each item. `read` returns the items after `after`, with
  no gap. A host that sees a gap treats it as a protocol violation.
- **`ack`** says the host has kept every item up to that position, so the addon may forget them. It
  never goes back, and it is never above `after`. Until an item is acknowledged, reading it again
  returns the same item, so a read whose answer was lost can be repeated. Reading at a position
  already acknowledged and forgotten is `stale`.
- **`state`** is `running`, `done`, `stopped` or `failed`. A final state is reported only with, or
  after, the last item. `error` comes with `failed`.
- **`input`** numbers what the host sends, from 1. A number already taken is answered again and has
  no second effect, so `send` can be repeated too, also after the end. A number that skips one is
  `invalid`. A full input queue is `busy`; new input for work that has ended is `stale`.
- **`stop`** asks the work to end. The items it had produced, and any it produces while ending, are
  still read before the state becomes `stopped`. Stopping twice, or after the end, is not an error.
- **`close`** forgets the stream, and stops the work if it is running. Closing a stream that is not
  there is not an error.

A stream that is not there is `not_found` to every other operation. `open` is `busy` when the addon
already has as many streams as it allows; a finished stream counts until it is closed. A request with
an unknown field, a position after the last item, or an `ack` above `after` is `invalid`. `after`,
`ack` and `wait_ms` are 0 when left out.

Batches keep v1's bounds: 256 items and 1 MiB. An item or input nests at most 60 levels, so that the
answer around it stays within the wire's 64; the guest's `write` refuses a deeper one. `wait_ms` is at most 1000. As in v1, a stream belongs
to an authenticated scope, and another scope gets `denied`.

### 2. The signal

An addon that declares the reverse operation `ready` of `ext.stream.signal/v2` calls it, with the
stream's `id`, when a stream that had nothing to read has something. The host then reads with
`wait_ms` 0. No read waits inside the guest, so a `stop` or `send` goes through at once.

A signal is a hint. Several may become one, and one may be lost without losing an event, because the
host also reads on a timer (5 seconds by default).

The engine takes the signal itself. It runs no hook of the host's, so a host that offers no services
has signals too, and so have hosts whose language takes hooks only on the calling thread (Ruby, Lua
and PHP).

Without signals the host reads with a wait. A stop is then delayed by at most that wait. This covers
C ABI and Wasm ABI guests, which have no reverse calls. It also covers readers
([3. A slow host](#3-a-slow-host)), which produce only while they are asked: an addon with a reader
does not declare `ready`, or its items would wait for the timer.

### 3. A slow host

The addon keeps items until they are acknowledged, up to a limit (1024 items or 4 MiB by default).
At the limit the producer waits. It never drops an item. Waiting means the work slows to the host's
pace. A producer that cannot wait, such as a device, says in its own events what it missed.

A guest SDK offers two kinds of producer:

- **a reader**, called for the next items, as in v1;
- **a writer**, for work on a thread of its own, whose `write` waits when the limit is reached.

Where a language has threads, the writer is enough, and Go has only that: a reader is a writer in a
loop. PHP and Lua have no threads, and a source guest runs on the host's. Their writer is a fiber or a
coroutine, which runs only while the host reads: `write` gives way to the host and goes on with its
next read. It is written like any writer and behaves like a reader, so such an addon does not declare
`ready`, and it answers a read at once whatever wait the host allows. The engine's host asks an addon
without signals that answers at once again only after a pause, from 5 to 100 milliseconds while
nothing comes.

### 4. Resume

What survives depends on what is still running, so `open` says so in `lifetime`:

| `lifetime` | The stream survives | Typical guest |
| --- | --- | --- |
| `session` | Nothing. It ends with the session | A child process, a source guest, a C ABI or Wasm ABI guest |
| `process` | A new session with the same running addon | A guest reached over a socket the host connects again |
| `durable` | The addon's own restart | An addon that keeps its items on disk |

Closing a session ends a child process and everything it started. A host that wants the work to
outlive it runs the addon as a process of its own and reaches it over
[a socket](../lib/pledge/README.md#socket-guests).

To resume, a host keeps each stream's `id` and the last position it saved. It opens a session and
reads after that position. A stream that did not survive is `not_found`: the host learns that the
work was lost, and is never given a stream with a hole in it.

A host saves an item before it acknowledges it. A crash between the two gives it the item again, with
the same `seq`, and it skips it.

Ext keeps no journal (decided 2026-12-30). `durable` is for the addon to provide, and the SDKs' own
buffer is memory only. What an SDK gives such an addon is the way back in: when the host reads a stream
the guest does not have, the SDK asks the addon for its work from that position on (`restore` in Python,
the first to have it), and it tells the addon when the host closed one, so that it can delete what it kept
(`forget`).

### 5. When the work does not stop

`stop` asks. A guest that ignores it can only be ended from outside: the host closes the session,
which ends a child process and what it started. A source guest cannot be ended that way
([source guests](adr-source-guests.md#decisions), decision 7), so work that must always be stoppable
runs as a process.

### 6. Where it lives

- **Rules:** fixtures in `lib/pledge/testdata/v1/stream-cases.json`, as sequences of calls and
  answers. Every guest and host runs them.
- **C engine, guest side:** `ext_pledge_event_streams`, beside v1's `ext_pledge_streams`, whose
  callbacks and options stay as they are. It answers the five operations from their JSON, and gives
  the work behind a stream a handle to write, take input and finish.
- **C engine, host side:** a described `stream` object over a host session, whether that was opened
  through the library interface or with the typed C functions most bindings use. It holds the position,
  checks for gaps, handles signals and the timer, and repeats a read whose answer was lost. Every
  binding reaches it through the engine's four functions and writes none of it again. v1 left this to
  each language. A call to the guest that times out or is given up closes the session, so a read looks
  at its own timeout and its cancellation between calls and never passes them on to the guest.
  When the guest refuses `open`, `start` answers with the guest's error as it is, since its codes there are the
  addon's own; each binding raises it as it raises any error of a guest. What the guest refuses of an open
  stream is a status.
- **Guest SDKs:** the pure-language guests add v2 beside v1 in their own language, as they did v1.

## Alternatives considered

- **Push each batch as a reverse call.** Fewer round trips. But it excludes C ABI and Wasm ABI guests,
  needs a second set of rules for a slow host, and still needs a pull to resume. The signal gives most
  of the speed.
- **Make progress reliable.** Progress is diagnostics for the call in flight, and its limit protects
  the host. Making it wait would let an addon stall the call.
- **Let a process guest serve calls concurrently.** It would fix the blocked stop, but it changes
  `ext.io.pc/v1` for every guest and host. It may be worth doing on its own merits, and this does not
  need it.
- **Extend v1.** Its decoders refuse unknown fields, so an old guest would reject the new requests.

## Order

1. Fixtures, and the C engine's two sides: the addon's and the host's. Done.
2. Go and Python, guest and host: one compiled language and one interpreted. Done.
3. The other languages: Rust, Zig, TypeScript, Ruby, PHP, Lua and .NET, guest and host; Swift, whose host
   is macOS only; and Java, guest only. Done.
4. Existing users of v1 move when their code is next touched. v1 stays until none is left.

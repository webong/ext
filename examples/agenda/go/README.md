# Embed an Agenda workflow in Go

The example opens three shared libraries from paths supplied by the application.
Agenda proposes graph transactions, Ledger commits them, and Plugin invokes the
example guest. The host commits a claim before invoking `install`. It then
reopens the store and records the outcome as unknown. A read-only `verify` call
finds one install marker and the host completes the original claim.

Build the shared libraries using the instructions for
[Agenda](../../../lib/agenda/README.md), [Ledger](../../../lib/ledger/README.md),
and [Plugin](../../../lib/plugin/README.md). From the repository root, build
the two example executables using the Go workspace.

```sh
demo=$(mktemp -d)
CGO_ENABLED=0 go build -o "$demo/host" ./examples/agenda/go/embedded-host
CGO_ENABLED=0 go build -o "$demo/guest" ./examples/agenda/go/guest
```

The workspace resolves the in-tree Go binding. A separate source module can
use a local module override during development and switch to a cengine release
that includes `cengine/agenda` once it is available.

Run the host from any directory with absolute paths to the shared libraries.
Use `.so`, `.dylib`, or `.dll` filenames for your platform and append `.exe` to
the executable names on Windows.

```sh
EXT_AGENDA_LIBRARY=/path/to/libext_agenda.dylib \
EXT_LEDGER_LIBRARY=/path/to/libext_ledger.dylib \
EXT_PLUGIN_LIBRARY=/path/to/libext_plugin_host.dylib \
  "$demo/host" -guest "$demo/guest"
```

The host prints `Agenda recovered a completed run through the file store
(install ran once)`. Use `-backend sqlite` with a SQLite-enabled Ledger build
to exercise the same flow on SQLite. Package acceptance builds the example
with cgo disabled and runs it outside the checkout with an empty `PATH`.

The example stages and reviews its own locally built guest, then deletes its
temporary store and marker after verification. An application owns provider
trust, authorization, timers, and how it reconciles an unknown outcome. The
cross-language acceptance tests exercise the same boundary with abrupt host
exit and a WASI guest.

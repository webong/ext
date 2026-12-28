# Go workflow examples

## Signal workflow from releases

`signal-workflow` starts an approval workflow, closes and reopens its file
graph store, and completes the waiting step with a signal. It sends the same
signal again and checks that Agenda acknowledges it without proposing another
transaction. The app creates and removes its own temporary store.

Use Go 1.25 or later and save the [source file](signal-workflow/main.go) as
`main.go` in an empty directory. You can use GitHub's **Raw** view to download
the file. The app uses `cengine` v0.5.0 and loads the two shared libraries
directly. You can run it without the Ext CLI or a repository checkout.

Download and extract the archives for your Go target from
[ext-agenda v0.3.0](https://github.com/webong/ext/releases/tag/ext-agenda-v0.3.0)
and [ext-ledger v0.5.0](https://github.com/webong/ext/releases/tag/ext-ledger-v0.5.0).
The filenames are `ext-agenda-0.3.0-<target>.tar.gz` and
`ext-ledger-0.5.0-<target>.tar.gz`. Compare each archive's SHA-256 against the
`checksums.txt` from its release. Extract the full archives beside `main.go`.

| Platform | Archive target | Agenda path inside its archive | Ledger path inside its archive |
| --- | --- | --- | --- |
| macOS | `macos-universal` | `lib/libext_agenda.1.dylib` | `lib/libext_ledger.0.dylib` |
| Linux | `linux-x86_64` or `linux-aarch64` | `lib/libext_agenda.so.1` | `lib/libext_ledger.so.0` |
| Windows | `windows-x86_64` or `windows-aarch64` | `bin/ext_agenda.dll` | `bin/ext_ledger.dll` |

From the directory containing `main.go`, create the module and run the app.
This command uses the macOS archives. On Linux, use the paths for your target
from the table.

```sh
export GOWORK=off CGO_ENABLED=0
go mod init example.com/signal-workflow
go mod edit -require=github.com/webong/ext/pkg/ext-go/cengine@v0.5.0
go mod tidy
go run -mod=readonly . \
  -agenda-library "$PWD/ext-agenda-0.3.0-macos-universal/lib/libext_agenda.1.dylib" \
  -ledger-library "$PWD/ext-ledger-0.5.0-macos-universal/lib/libext_ledger.0.dylib"
```

On Windows, run these PowerShell commands. Set `$target` to
`windows-aarch64` for an ARM64 Go installation.

```powershell
$env:GOWORK = 'off'
$env:CGO_ENABLED = '0'
$target = 'windows-x86_64'
go mod init example.com/signal-workflow
go mod edit -require=github.com/webong/ext/pkg/ext-go/cengine@v0.5.0
go mod tidy
go run -mod=readonly . -agenda-library "$PWD/ext-agenda-0.3.0-$target/bin/ext_agenda.dll" -ledger-library "$PWD/ext-ledger-0.5.0-$target/bin/ext_ledger.dll"
```

Expected output

```text
Workflow completed after reopening the file store. Signal replay acknowledged at revision 2.
```

## Pledge-backed recovery from a checkout

This example opens three shared libraries from paths supplied by the application.
Agenda proposes graph transactions, Ledger commits them, and Pledge invokes the
example guest. The host commits a claim before invoking `install`. It then
reopens the store and records the outcome as unknown. A read-only `verify` call
finds one install marker and the host completes the original claim.

Build the shared libraries using the instructions for
[Agenda](../../../lib/agenda/README.md), [Ledger](../../../lib/ledger/README.md),
and [Pledge](../../../lib/pledge/README.md). From the repository root, build
the two example executables using the Go workspace.

```sh
demo=$(mktemp -d)
CGO_ENABLED=0 go build -o "$demo/host" ./examples/agenda/go/embedded-host
CGO_ENABLED=0 go build -o "$demo/guest" ./examples/agenda/go/guest
```

Run the host from any directory with absolute paths to the shared libraries.
Use `.so`, `.dylib`, or `.dll` filenames for your platform and append `.exe` to
the executable names on Windows.

```sh
EXT_AGENDA_LIBRARY=/path/to/libext_agenda.dylib \
EXT_LEDGER_LIBRARY=/path/to/libext_ledger.dylib \
EXT_PLEDGE_LIBRARY=/path/to/libext_pledge_host.dylib \
  "$demo/host" -guest "$demo/guest"
```

The host prints `Agenda recovered a completed run through the file store
(install ran once)`. Package acceptance builds the example
with cgo disabled and runs it outside the checkout with an empty `PATH`.

The example stages and reviews its own locally built guest, then deletes its
temporary store and marker after verification. An application owns provider
trust, authorization, timers, and how it reconciles an unknown outcome. The
cross-language acceptance tests exercise the same boundary with abrupt host
exit and a WASI guest.

For a full **inspect → propose → approve → execute → verify** action workflow
with explicit proposal approval and interruption recovery, see
[approved-action/README.md](approved-action/README.md).

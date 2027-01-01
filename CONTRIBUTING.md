# Contributing to ext

New to ext? Run [`examples/starter`](examples/starter/README.md) first. It takes a few minutes and shows what ext
does. The [README](README.md) has the repository map.

To report a bug, open an issue with what you ran, what you expected and what happened, with your operating
system and the version of the ext package. If ext lacks something you need, open an issue that describes the need before you
write the code: where a change belongs is easier to settle first. Small fixes need no issue.

## Where a change belongs

Ext is a set of libraries that unrelated kinds of software build on. **A change belongs here if unrelated
programs would use it and it can be described without naming a product or a type of app.** The rest belongs to an
app or an adapter, which ext carries without knowing what it means.

| Your change | Where |
| --- | --- |
| How programs start, check and call each other; packages and trust | [`lib/pledge`](lib/pledge/README.md), in C, first. The language SDKs follow it |
| Finding and recording what is on a machine | [`lib/ledger`](lib/ledger/README.md) |
| Workflows | [`lib/agenda`](lib/agenda/README.md) |
| One language's API | its SDK in [`pkg/`](pkg/README.md) |
| Something an operating system provides, such as its clipboard | its platform package: `pkg/ext-darwin`, `pkg/ext-android`, `pkg/ext-windows` or `pkg/ext-linux` |
| The `ext` command | [`bin/cmd`](bin/cmd/README.md) |
| A named browser, package manager, cloud, model provider or tool | an adapter, in one of the [adapter repositories](docs/adapter-repositories.md), not here |
| A contract for one kind of app | that app |

Three rules catch most mistakes:

- **The fixtures are the contract.** A change to what crosses between programs starts in the shared fixtures
  (`lib/pledge/testdata`, `lib/ledger/testdata`, `tests/fixtures`), and every implementation is held to them.
- **The three C libraries do not depend on each other.** The program that uses them joins them.
- **Vendored code stays unmodified.** Ask before adding a dependency.

[AGENTS.md](AGENTS.md) has every rule in detail, for people as well as coding agents. The decisions behind them are the
`adr-*.md` files in [`docs/`](docs).

## Build and test

Nothing builds the whole repository. Build and test the part you change, from the repository root. The C libraries
need CMake 3.18 or later and a C compiler.

| Part | Command | Also needs |
| --- | --- | --- |
| `lib/pledge` | `EXT_ENGINE_C_ONLY=1 scripts/pledge-test.sh`; without the variable, the Go suites on it too | Go for the second |
| `lib/ledger`, `lib/agenda` | `scripts/ledger-test.sh`, `scripts/agenda-test.sh` | |
| Go modules | `go test ./...` in the module's directory | Go |
| Python, TypeScript, Ruby, PHP, Lua or .NET SDK | `scripts/lang/<language>.sh test` (`python`, `ts`, `ruby`, `php`, `lua`, `dotnet`) | that language |
| Those languages as hosts | `EXT_HOST_CASES_TARGETS=python scripts/host-cases.sh` | Go, and that language |
| Rust or Zig SDK | `EXT_CROSSLANG_CHECKS=rust EXT_CROSSLANG_SUITE=0 scripts/plugin-crosslang.sh` | Go, and that language |
| Java SDK | `scripts/ext-android.sh` | JDK 17 |
| Swift SDK | `swift test --package-path pkg/ext-darwin` | macOS and Xcode |
| The starter example | `scripts/starter-example.sh` | Python 3 and Node.js 22 |
| Documentation | `python3 scripts/check-doc-paths.py` | Python 3 |

A change to the headers or sources that `pkg/ext-zig` copies from `lib/pledge` also needs `scripts/ext-zig-sync.sh`.

CI runs more than you can on one machine. Each check is named for its script: `runtime/es (sdk, ubuntu-latest)` runs
`scripts/ci/jobs/runtime/es/sdk.sh`. [CI](docs/ci.md) explains how checks are chosen and how to add one.

## Pull requests

1. Fork the repository and branch from `main`.
2. Keep to one change, with its tests and its documentation. A bug fix comes with a test that failed before it.
3. In the description, say what changes for someone who uses ext, and what you tested and on which system. Say what you
   could not test.
4. Leave versions and tags alone. Releases are made separately ([module versioning](docs/module-versioning.md)).

A maintainer reviews every pull request from outside. The review asks, in this order:

1. Does it belong in ext, and in this part of it?
2. Is it correct, including when something fails, and do the tests show it?
3. Does it keep the contract, and do all languages still agree on it?
4. Can the next person read it?

CI has to pass. A check that never ran because no runner was free does not count against you. A maintainer merges
the pull request with a merge commit, so its commits stay as you wrote them: give each a message that says why.

You may use coding agents. You answer for what you send, so read and run it first.

By contributing you agree that your work is under the repository's [MIT licence](LICENSE).

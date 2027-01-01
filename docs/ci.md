# CI

Engine, Base and Runtime run on every push to `main` and every pull request. Each runs its selected cells in parallel and reports one stable result check for the workflow.

| Workflow | Asks | Areas |
| --- | --- | --- |
| Engine (`engine.yml`) | Do the C libraries in `lib/` work across toolchains and architectures? | `engine/*` |
| Base (`base.yml`) | Do the products built on them work: the `ext` command, ctx, ctn and cto? | `base/*` |
| Runtime (`runtime.yml`) | Does every language and every machine run it: each language SDK, Go among them, and the native platform packages of each OS? | `runtime/*` |

The three run the same jobs, kept once in `.github/ci/workflow.yml`; `scripts/ci/workflows.py` writes
`engine.yml`, `base.yml` and `runtime.yml` from it, and each workflow's `plan` job fails when one of them
differs (`workflows.py --check`). Edit the template and run the script, never the generated files. The
template sits outside `.github/workflows` because GitHub lists every file there as a workflow. The jobs:

| Job | Does |
| --- | --- |
| `plan` | validates the tables, checks that every repository path and relative link in the Markdown exists (`scripts/check-doc-paths.py`; a deliberate exception goes in its `ALLOW`), and runs `scripts/ci/plan.py`, which picks the cells to run |
| `build` | builds `lib/pledge` and `lib/ledger` once per runner for the cells that share that build (see below); skipped when none does |
| `test` | the matrix: one check per cell, such as `runtime/go (sdk, ubuntu-latest)` |
| `result` | the workflow's one stable check (`Engine result`, `Base result`, `Runtime result`), which passes when the jobs before it did |

GitHub shows each matrix cell as a check with its own runner and logs. Branch rules can require the
three stable result checks and use them across changes to the matrix.

## How a run is planned

Each of the three runs `scripts/ci/plan.py` for itself using `.github/ci/areas.json`. That table lists every **area**, the tools it tests, the paths that
concern it, and its jobs, each with its **cells**. A cell is one run: its name, its runner, the
toolchains it needs (`setup`), its values (`vars`) and its script. The plan picks the cells; its
summary on the run page says how many per area.

An area is named `<workflow>/<name>`, and the workflow it names runs its jobs:

| Area | Tests |
| --- | --- |
| `engine/pledge` | `lib/pledge`, the C plugin engine, on every toolchain (`posix`, `windows`, `windows-arm64`, `windows-msvc`), its suites under the address, undefined-behavior and thread sanitizers with the installed-package check (`sanitize`, on Linux and macOS), its fuzzer (`fuzz`, with `ci:full`), and the Go and C engines measured against each other (`bench`, each linkage on Linux and static on macOS, only on a push to `main` and without failing the run; the report is the cell's artifact) |
| `engine/ledger` | `lib/ledger`, the C ledger, on every toolchain |
| `engine/agenda` | `lib/agenda`, the C workflow engine, on every toolchain |
| `engine/embed` | the static ledger, Agenda and pledge linked into one shared library that exports none of their API, loaded beside Ext's own shared libraries (`tests/embed`) |
| `engine/c2go` | the ccgo translation of the C libraries to Go, on each platform |
| `runtime/go` | the Go SDK modules (`pkg/ext-go`) and the Go examples with the race detector (`sdk`); the modules on each OS and the bindings' tests against the real lib/pledge and lib/ledger, `scripts/ext-go-native.sh` (`native`); the host cases on the Go host (`hosts`, `hosts-windows`); and the C ABI guests and host cases without cgo (`purego`) |
| `runtime/rust` | the Rust SDK (`pkg/ext-rust`): its checks, its binding of the C engine, statically or dynamically linked, and the guest core in WASI |
| `runtime/zig` | the Zig SDK (`pkg/ext-zig`): its checks and its binding of the C engine, statically or dynamically linked |
| `runtime/es` | the ECMAScript SDK (`pkg/ext-ts`): its Node.js addon over the C engine, statically or dynamically linked (`engine`), and the TypeScript JSON-line SDK (`sdk`) |
| `runtime/swift` | the Swift SDK (`pkg/ext-darwin`): its package tests and the Objective-C check, on macOS |
| `runtime/java` | the Java SDK (`pkg/ext-android`) over JNI on the JVM |
| `runtime/python`, `runtime/ruby`, `runtime/php`, `runtime/lua`, `runtime/dotnet` | each JSON-line SDK (`sdk`, and the Lua rock as `rock`) and the shared host cases on that language's host (`hosts`, `hosts-windows`), and the examples whose host is Python (`examples`, in `runtime/python`) |
| `runtime/interop` | every language against each other, statically or dynamically linked: the cross-language suite (`tests/crosslang`) on the Go engine (`go-engine`, once per OS), the Go binding and the suite on the C engine (`c-engine`, each linkage on Linux and macOS) |
| `base/ext` | the `ext` command on each OS: package acceptance, the product programs, the Windows source installer on Windows, and the installer and native integration tests elsewhere |
| `base/ctx` | the context manager (`src/ctx`, with its web, system and ledger contracts) and its examples, on each OS |
| `base/ctn` | the content manager (`src/ctn`) and its intelligence contracts, with the race detector |
| `base/cmd` | the C++ `ext` command (`bin/cmd`): a CMake build against `lib/pledge` and `lib/ledger`, its unit tests and its end-to-end scripts on the real binary, on Linux (and on macOS with `ci:full`) |
| `base/cto` | control (`src/cto`): `cto exec` over the engine's confinement, and admission |
| `runtime/darwin` | `pkg/ext-darwin` on Apple platforms: the iOS builds and Swift tests of the native libraries and the CoreML adapter through CTN (`swift`), the mobile peers on the iOS Simulator: `ExtPeerMobileTests` and the two-app examples, over the App Group, by push wake and by Universal Link (`peers-simulator`), the iOS and macOS packages with the web module, its port checked against Go's answers, and the WebKit workspace (`package`), and the WAMR host on Apple platforms (`wamr`) |
| `runtime/android` | `pkg/ext-android`: the portable and Android Java contracts on the JVM (`java`), the Android package with the web module (`package`), and the WAMR host on the JDK (`wamr-jdk`) and in the Android emulator (`wamr-emulator`), and the mobile peer examples in the emulator, over Binder, by App Link and through a relay that wakes the provider with a stand-in for FCM (`peers-emulator`) |
| `runtime/windows` | `pkg/ext-windows`: the network and clipboard guests and the ONNX guest through CTN (`guests`), the system and WebView2 libraries with the interactive pointer check (`desktop`), every .NET library's tests and NuGet packages (`libraries`), and the sealed surface and WebView2 peer guests driven through ext on a desktop (`peer`) |
| `runtime/linux` | `pkg/ext-linux`: the network library and guest, the .NET ML library and the ONNX guest through CTN (`guests`), the real desktop session (`desktop`), Ext's own compositor (`compositor`), and the windows of an X11 desktop (`surface`) |
| `runtime/web` | `pkg/ext-web`, the browser extension library |
| `runtime/publish` | what publishing relies on: the `dist/` branches (`dist-branch`) and every module built on its own against published versions (`standalone-modules`, on a push to `main`) |

A cell's check is named for its area, and its script follows the area: an area with one job names
its cells `<area> (...)`, as in `runtime/rust (ubuntu-latest)`, and runs `scripts/ci/jobs/<area>.sh`; an
area with several puts the job first in the brackets, `<area> (<job>, ...)`, as in
`runtime/go (sdk, ubuntu-latest)`, and runs `scripts/ci/jobs/<area>/<job>.sh`. A PR that runs part of
a suite adds the parts it chose: `runtime/go (hosts, ubuntu-latest) [python]`. `plan.py --check` enforces both,
and that an area's name starts with a workflow in `.github/workflows`. One matrix per workflow
runs the selected cells of its areas and any requested release dry runs.

Before the matrix, a **build stage** (`build` in `.github/ci/workflow.yml`) builds `lib/pledge` and `lib/ledger` once
per runner for the jobs marked `"lib": true`. These are the Runtime language jobs that run the C libraries. Each
build is `scripts/ci/build-lib.sh`:

- `pledge/` is lib/pledge's Release build with its shared library: the static and shared host
  libraries, so one build serves both linkages, and the test programs the suites use as guests.
- `ledger/` is lib/ledger's Release build with its shared library and tests.

The stage uploads both as one tar archive (an artifact keeps no file modes). Each Linux and macOS
cell of such a job downloads its runner's archive and unpacks it at `$RUNNER_TEMP/ext-lib`, the path
it was built at. `scripts/ci/jobs/lib.sh` then exports `EXT_PLEDGE_BUILD_DIR` and
`EXT_LEDGER_BUILD_DIR`. `pledge-cengine.sh`, `host-cases.sh` and the Go and Node SDK jobs use those
instead of building, and build their own when they are unset, as they do locally. Windows cells
still build their own. The plan's summary lists the builds.

Every cell does the same thing: check out, run `.github/actions/setup` with its `setup` values (one
composite action that knows every toolchain), export its `vars` as `MATRIX_<KEY>`, and run its
script with bash. A script is the old job's steps in order; `scripts/ci/jobs/lib.sh` gives them the
runner's handling of `$GITHUB_ENV` and `$GITHUB_PATH` between steps and helpers for MSYS2 and
PowerShell steps. A cell may also name an artifact to keep, the Android emulator to run a script
in, or `autocrlf_off` (Git keeps Windows line endings off before checkout).

On a Ruby-only PR, the planner runs `runtime/ruby`: the Ruby SDK matrix and the host cases on the Ruby host.
Each language's jobs take `lib/pledge` from the build stage; `scripts/pledge-cengine.sh` and
`scripts/plugin-crosslang.sh` take the bindings, hosts and checks to run from the environment, and
run everything when none are given.
Every language job in `runtime/*` lists `lib/ledger/**` in its paths, so a change to the C ledger runs the SDKs that
bind it as well as the `engine/ledger` area.
The PHP, Lua, Python, .NET, and TypeScript SDKs have their own path rules. Shared engine changes
and conformance fixtures can select several suites. Jobs with `pr_platform_paths` can select their
native runners for those paths when a PR has no explicit platform label. A PR that changes the C
sources of `lib/pledge`, `lib/ledger` or `lib/agenda` builds and tests that library with MSVC this
way (their `windows-msvc` jobs), since the Windows release archives are built with it; a failure there
fails the run.

| Event | Areas | Platforms |
| --- | --- | --- |
| push to `main` | those whose `main_paths` match a changed file (all, when `main_paths` is null) | all |
| pull request with `tool:` labels | those tagged with a labelled tool | `platform:` labels, else linux |
| pull request without `tool:` labels | jobs whose area paths, job paths, or suite target paths match | `platform:` labels, else Linux plus applicable native runners |
| pull request labelled `ci:full` | all, with the on-request jobs | all |
| manual run | as a pull request, from `-f labels=...` | as a pull request |

There is no scheduled run, to keep CI cost down. A job marked `"on_request": true` in `areas.json`
is slow or needs a real device session: the C engine fuzzer, the real PipeWire and Wayland desktop
session, the Android emulator suite and the iOS Simulator suite. It runs only when a pull request or
a manual run carries `ci:full`, never on a push to `main`. A job marked `"push_only": true` (the
standalone-module check, which needs published sibling versions) runs only on a push to `main`.
The Android emulator also runs the mobile peer examples (Binder, the push wake through the relay, and the App Link handoff), but as a job of its own that is not
on request (`runtime/android (peers-emulator)`): like any Android cell it runs only with
`platform:android` (or `ci:full`, or a push to `main`), and only when an example, the SDK's peer or
guest code, or the engine's peer services change, so a mobile peer change can be checked on a device
without running every platform.
Its iOS counterpart, `runtime/darwin (peers-simulator)`, runs `ExtPeerMobileTests` and the iOS examples
(`scripts/mobile-peers-ios.sh`, `scripts/mobile-peers-handoff-ios.sh`) on the iOS Simulator. It runs with
no label whenever one of them, the SDK's peer or guest code, or the peer fixtures change, or with
`platform:ios`, and it runs on the self-hosted Mac (see below).

A cell can be marked `"on_request": true` too. These are macOS cells that repeat what another macOS
cell already checks: the static linkage where the dynamic one runs (Rust, Zig, ES, interop
`c-engine`), the JSON-line SDKs where their hosts run (Ruby, PHP, Lua, .NET), plain-JVM Java, the
Go-engine interop suite, the `ext` command's own tests (`base/cmd`), whose binary `base/ext`
builds and drives on macOS while `base/cmd` runs the tests on Linux, and the PHP, Lua and .NET hosts,
which load the engine's shared library on macOS as the Python host does (ctypes) while the Ruby host
covers a native extension built against it, and the Python examples. A push to `main` then runs only the non-`on_request`
macOS cells (24 instead of 42), routing the `self_hosted` subset (14) to the self-hosted runner
when it is set so it asks GitHub for only the remaining hosted macOS runners (10).
Starting every macOS cell at once had left some cells waiting long enough for GitHub to cancel them. They run
with `ci:full`, and a job must keep at least one cell that is not on request (`plan.py --check`).

When GitHub is short of hosted macOS arm64 runners, it cancels a job that no runner picked up ("The
job was not acquired by Runner of type hosted even after multiple attempts"); that job ran no steps,
and its run fails. Two things make this rarer:

- The macOS cells run in a matrix of their own, `test-macos`, at most three at a time per
  workflow (`max-parallel`), so fewer of them wait for a runner at once. Their check names are the same.
- Cells marked `"self_hosted": true` run on a self-hosted macOS runner when the repository variable
  `CI_SELF_HOSTED_MACOS` holds its labels (`self-hosted,ext-mac`), on a push, a manual run or a pull
  request from a branch of this repository, never on a fork's. See below.

When it still happens, re-run the run's failed jobs by hand (`gh run rerun <run> --failed`, or "Re-run
failed jobs" on the run's page) once it has finished. For a release, that also runs the publish jobs
that were skipped behind the build cell. No workflow re-runs anything on its own.

Release checks a published `ext-windows` release on a Windows desktop once it is out (job
`windows-consumer`, "Published consumer (Windows)"): the released packages in a clean consumer
(`scripts/published-consumer.sh`) and the surface fixture from the tag's source with
`--require-interactive`. To check an existing release again, publish its tag by hand (`gh workflow
run release.yml -f package=ext-windows -f tag=ext-windows-vX.Y.Z`). The Windows peers themselves are
the `runtime/windows (peer, windows-latest)` cell, which builds the sealed surface and WebView2 guests,
drives them through ext and keeps the candidate packages as the artifact `windows-peer-candidates`.

Adding or removing a label re-plans a pull request's run, and a newer run of the same pull request
cancels the older one. A push to `main` never cancels another: every merge finishes its own run, so a
failure stays on the commit that caused it. Before, the next merge cancelled it, and since a run tests
only the paths its merge changed, the run after could pass without testing what had failed. The cancelled run's `<Workflow> result` check is skipped rather than
failed, since the newer run reports its own; a skipped check counts as passing for a branch rule, so
a run cancelled by hand with no newer run behind it should be re-run before merging. Pull request
tests use Linux by default. Platform labels, `ci:full`,
and release dry runs can schedule other runners. Main tests cover every platform.

### The self-hosted macOS runner

A macOS cell marked `"self_hosted": true` in `areas.json` may run on a self-hosted Apple silicon runner
instead of a hosted one. The planner sends it there when it is given that runner's labels: the `plan` job
passes the repository variable `CI_SELF_HOSTED_MACOS` (comma-separated, such as `self-hosted,ext-mac`)
for a push, a manual run or a pull request from a branch of this repository, and nothing for a pull
request from a fork. A routed cell keeps its name and `runner`, so its check keeps its name; it gains
`runs_on` (the labels, which the workflow runs it on) and `self_hosted`. It runs in the uncapped matrix,
since each runner instance takes one job at a time. It builds `lib/pledge` and `lib/ledger` itself
rather than taking the shared build: a build holds the absolute paths of the runner directory it was
made in, which differ between the instances on one machine, and on Apple silicon it takes about 15
seconds, no longer than the upload and download it replaces. Several instances can serve the same
labels. On that runner each cell, a release's build cells included, first sets `HOME` to a directory under `$RUNNER_TEMP`, which the
runner empties after every job: Ext finds its per-user roots, caches and trust from `$HOME`, and a
test must not touch those of the machine's owner. `setup-go` finds its caches the same way, so without
this it would save the owner's own Go caches as the repository's.

Only cells whose setup stays inside the runner's own directories are marked: Go, Node and Java come
from the runner's tool cache, and Zig is unpacked in the job. The cells that set up Lua
(`leafo/gh-actions-lua` runs `brew install readline ncurses` on macOS, which also auto-updates
Homebrew), Rust (rustup changes the user's default toolchain), Python (its macOS builds install
system-wide), Ruby (its prebuilt Rubies expect the hosted tool cache path), PHP (installed with
Homebrew) or .NET
(installed in `~/.dotnet`) stay hosted, as do the Intel cells and the other Swift cells.
`runtime/darwin (peers-simulator)` is marked: the Mac has Xcode, its iOS Simulator runtime and XcodeGen
(the job fails there rather than install it with Homebrew; a hosted runner installs it). It takes the
lock `/tmp/ext-ci-ios-peers.lock` first, so the runner instances run it one at a time: its examples
listen on fixed ports (the relay on 47661, the local domain on 443). Each run makes an iPhone of its
own (`ext-ci-peers`; the handoff run makes `ext-handoff`) and deletes it, so the machine owner's
Simulators are never used, and a device a killed run left behind is deleted by the next. Simulator
devices live in the owner's `~/Library/Developer/CoreSimulator` whatever `HOME` says. The cells that
drive the desktop (`runtime/darwin (swift)`, with the clipboard, audio and pointer checks) stay
hosted, so a run never takes over the clipboard or the pointer of the Mac's owner.

The routing is not the security boundary: a fork's pull request can edit the workflows themselves. The
repository therefore requires approval before a workflow from any outside contributor runs. To send
every cell back to hosted runners, for instance while the runner's machine is away, clear the
variable: `gh variable delete CI_SELF_HOSTED_MACOS`. A job sent to an offline self-hosted runner
waits for it instead of failing.

## Labels

- `platform:linux`, `platform:macos`, `platform:windows`, `platform:ios`, `platform:android`
- `tool:go`, `tool:c`, `tool:rust`, `tool:es` (also `tool:js`, `tool:javascript` or `tool:ecmascript`), `tool:zig`, `tool:python`, `tool:ruby`,
  `tool:php`, `tool:lua`, `tool:csharp`, `tool:swift`, `tool:java`
- `ci:full`
- `release:<package>` adds that package's dry-run build cells to its owning workflow.

A tool may answer to other names, listed in `tool_aliases` in `areas.json`. An unknown `tool:`, `platform:`, or `release:` label fails planning.

For a manual PHP run on macOS, use
`gh workflow run runtime.yml --ref <branch> -f labels=tool:php,platform:macos`.

A job may list its own `tools`, narrower than its area's: `tool:c` then runs the WAMR cells of
the `runtime/android` area, not its Java ones.

## Languages

Each language's own tests live in `scripts/lang/<language>.sh` (`test`, and commands such as `pack`
or `typecheck`), which the job scripts call. The cross-runtime suites
(`scripts/plugin-crosslang.sh`, `pledge-cengine.sh`, `plugin-wasi-core.sh`,
`host-cases.sh`, `library-cases.sh`) test the languages against each other: they run in `runtime/interop` and in each
language's `hosts` jobs.

## Adding to CI

No change here adds a workflow file.

- **A cell** (a version, an OS): add it to its job's `cells` in `areas.json`.
- **A job that runs lib/pledge or lib/ledger:** mark it `"lib": true` and read `EXT_PLEDGE_BUILD_DIR`
  and `EXT_LEDGER_BUILD_DIR` when they are set, rather than building the libraries again.
- **A job:** its script under `scripts/ci/jobs/<area>/`, and its entry (with its `cells`) in its
  area in `areas.json`; the area's name says which workflow runs it. Adding a second job to a
  one-job area renames the first job's cells and moves its script to `scripts/ci/jobs/<area>/`.
  Use job-level `pr_paths` (and `main_paths`) when it has narrower dependencies than the area.
  For a shared suite with independent test sections, define the `targets` (the area's, or the
  job's own where an area's jobs differ) and mark the job `targeted`. The script reads `MATRIX_TARGETS` for focused PR runs and runs all sections by default.
- **A language:** a `scripts/lang/<language>.sh`, its toolchain's inputs and step in
  `.github/actions/setup/action.yml` if it needs a new one, its cells, a tool name in `areas.json`,
  and the `tool:` label.
- **An area:** name it `<workflow>/<name>` for the workflow that should run its jobs.

The plan job validates both tables and checks for missing or misnamed scripts, area names that
name no workflow, and unknown runner platforms.

## Releases

Add `release:<package>` to a pull request to rehearse packaging in the package's owning workflow.
For example, `release:ext-pledge` runs in Engine, `release:ext` runs in Base, and
`release:ext-zig` and `release:ext-ios` run in Runtime. Multiple labels can request multiple
packages. Release cells run on their configured runners, including when a PR has `tool:` or
`platform:` labels.

The package table in `.github/ci/releases.json` stores each tag prefix, build matrix, and publish
settings. Base owns packages without an explicit workflow. For packages that build in
`prepare.sh`, the rehearsal runs that script and uploads
its output with a dry-run version. For a manual Zig rehearsal, use
`gh workflow run runtime.yml --ref <branch> -f labels=release:ext-zig`.

Actual publishing runs through `.github/workflows/release.yml` on version tags or manual tag
recovery. Keeping the workflow at that path preserves the registry trusted-publisher identity.
See [module versioning](module-versioning.md) for tag and version rules. Push a release tag with
`scripts/release-tag.sh`, which waits until no other run is asking for the same macOS runners.

| Run | Packages | Publishes |
| --- | --- | --- |
| tag push | the package whose prefix the tag starts with (the longest prefix wins) | yes |
| pull request with `release:<package>` | the labelled packages in Engine, Base, or Runtime | no |
| `gh workflow run release.yml -f package=<name> [-f version=X.Y.Z]` | that package | no |
| `gh workflow run release.yml -f package=<name> -f tag=<tag>` | that package, which must own the tag | yes, as the tag's push would |

The jobs, the same for every package:

| Job | Does |
| --- | --- |
| `build` | runs the package's build cells (`scripts/release/<package>/build.sh`, one cell per platform where it has several; the Android emulator where the cell names it) and uploads `release-out/` |
| `publish` | downloads the build into `dist/`, runs `prepare.sh` (verify the checksums, or for `ext` test and assemble the release), attests `dist/*`, and runs `release.sh` (the GitHub release) |
| `crates`, `npm`, `pypi`, `nuget` | the registry a package names, in that registry's environment |
| `distribute` | `distribute.sh`, which pushes the package's `dist/` branch (`ext-ios`, `ext-macos`, `ext-zig`) |
| `windows-consumer` | for `ext-windows`, the published release in a clean consumer and the interactive surface fixture, on a Windows desktop |

`publish` and `distribute` require a tag with the package's own prefix, pushed or named by a
manual publish. Each registry job also checks its package's literal tag prefix and runs only when
the registry is set up: `crates`, `npm` and `pypi` need the repository variable `EXT_CRATES_PUBLISH`,
`EXT_NPM_PUBLISH` or `EXT_PYPI_PUBLISH` set to `true`, and `nuget` needs `EXT_NUGET_SOURCE`. Without it the
tag makes its GitHub release only. A tag that matches no package fails routing.

A manual publish (`-f tag=<tag>`, with `version` empty) is for a tag whose push started no run.
GitHub sends no push event when more than three tags arrive in one push, and the ruleset forbids
deleting a tag to push it again, so push release tags one per `git push`. The run uses this
workflow from the branch it is started on, checks out the tagged commit in every job, routes the tag
as its push would, and gives the scripts the tag as `GITHUB_REF_NAME`.

To add a package, create its scripts under `scripts/release/<package>/`, assign it an owner in
`releases.json`, add its `release:<package>` label, and add its tag pattern to `release.yml`.
The publisher's route job validates the scripts and tag patterns.

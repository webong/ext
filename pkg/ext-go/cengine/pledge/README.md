# Native Go plugin host

This package binds `lib/pledge` through its described library interface. C owns
session admission, lifecycle, reverse-call routing and registry behavior. Go
supplies application policies and optional `engine.Backend` transports. It does
not fall back to the reference Go host.

Use `Default()` for the configured engine, or open a shared library with
`cengine/library.Open` and pass it to `Bind`. `BindInterface` binds the same API over any driver
of the engine's library interface (`ext_pledge_open`, `_call`, `_close`): purego (`Bind`), the
linked C library (`cgoengine/pledge/linked`, cgo) or a translation. `pledgetest.Run` holds a bound
library to the checks every driver passes; each driver's test calls it. `Library.Open` accepts the shared
`engine.Options` model and a Go transport; `Library.OpenProcess` lets C launch
the guest. Close sessions and registries when finished. Installed packages use
`cgoengine/pledge/host`. `Library.Objects()` exposes the described C library
interface, including package-store and trust operations.

Two subpackages hold host conventions that need no library at all:

- [`home`](home): Ext's per-user roots (`Config`, `Packages`, `Adapters`, `Intelligence`, with
  `EXT_HOME`, `EXT_ADAPTER_HOME` and `EXT_INT_PACKAGE_ROOT`).
- [`trust`](trust): the `State` of a scoped trust record (`Untrusted`, `Trusted`, `Changed`) that the
  engine's trust services report. The trust file is the engine's.

Both moved here from `engine/plugin/host` on 2026-12-16.

Two subpackages bind the engine's execution graph and need only the described library:

- [`processgraph`](processgraph): ordinary commands on the C execution graph.
  `exec.Cmd` is a launch specification only; C owns process lifetime.
- [`graphcall`](graphcall): one call to an installed, approved provider through the
  engine's execution graph, hosted by the caller. A program that needs a capability another package
  serves uses it when no host routes the call for it; the plan decides which package provides it.

The default loader checks `EXT_PLEDGE_LIBRARY`, an embedded library provider,
and `ext-lib` beside the executable. A no-cgo Go build still needs the native
shared library at runtime.

Run the native host and standalone command acceptance gate from the repository:

```sh
bash scripts/package-acceptance.sh
```

The tests require a built `lib/pledge` library; the gate supplies it and fails
if required host checks are skipped.

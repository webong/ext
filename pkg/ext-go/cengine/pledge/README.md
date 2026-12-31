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
`cengine/pledge/host`. `Library.Objects()` exposes the described C library
interface, including package-store and trust operations.

`Session.OpenStream` starts an event stream of the guest (`ext.stream/v2`,
[ADR](../../../../docs/adr-event-streams.md)), and `ResumeStream` reads one on after a saved position:

```go
stream, err := session.OpenStream(ctx, parameters, pledge.StreamOptions{})
for {
	batch, err := stream.Read(ctx, 0) // waits for items, or the end
	if err != nil { return err }
	if n := len(batch.Items); n > 0 {
		// store batch.Items first, then let the guest forget them:
		stream.Ack(batch.Items[n-1].Seq)
	}
	if batch.Ended() { break }
}
```

`Send` and `Stop` go through while a `Read` waits. A `Read` given up through its context leaves the
session and the position as they were. A Go guest serves streams with
`engine/plugin/guest/eventstream`.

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

## The package store

`host/store` owns installation, replacement, removal, and verification for sealed
packages, through the engine. `CopyOptions.PreserveExecutableArtifacts` is an explicit option for
hosts whose packages include executable helpers outside the declared entrypoint;
ordinary installs keep those files non-executable.

### Installing from a pinned archive

`Store.InstallArchive` installs a package, or upgrades the installed one of the same ID, from a
zip, `.tar.gz` or plain tar named by a local path or an HTTPS URL and pinned by its SHA-256:

```go
installed, err := s.InstallArchive(ctx, store.Archive{
    Source: "https://example.com/releases/reader-1.2.0.tar.gz",
    SHA256: "…", // required
    ID:     "example/reader", // optional: the package the archive must hold
}, store.ArchiveOptions{})
```

The format is read from the content, not the name, and an unrecognized one is `ErrUnsupported`.
Formats that need a dependency (zstd, xz) are not supported. The archive is checked against the digest before
anything is extracted; extraction is bounded by the store's `Limits` (`MaxArchiveBytes`,
`MaxTreeFiles`, `MaxTreeBytes`, `MaxArtifactBytes`) and refuses links, special files, absolute paths
and paths that leave the destination. The manifest may sit at the top of the archive or in one
top-level directory. What was extracted is then installed like a directory, so it is verified
against its manifest.

A successful install writes a `Receipt` (`Store.Receipt`) under `.receipts` in the root: the archive
digest and the package revision it produced. A repeated call with the same digest returns the
installed package without reading or downloading the archive, once that package has verified again.

`Download`, `NewDownloadClient` and `ExtractArchive` are the same steps on their own. The default
client follows at most `MaxDownloadRedirects` redirects, to HTTPS URLs without user information or a
fragment only, and removes `Authorization`, `Cookie` and `Referer` from a redirected request; pass
your own through `ArchiveOptions.Client`. The store runs the install in the C engine
(`ext_pledge_store_install_archive`: the digest check, the extraction, the install or upgrade and the
receipt), which the other language bindings share; it downloads an HTTPS source in Go first, since the
engine leaves fetching to its caller. `ExtractArchive` and `Download` are Go.

What an archive install and a download must do is fixed as fixtures every language's store runs:
`lib/pledge/testdata/v1/archive-cases.json` with the archives beside it, and `download-cases.json`.
`TestArchiveCases` and `TestDownloadCases` hold the store to them;
`EXT_UPDATE_FIXTURES=1 go test -run TestWriteArchiveFixtures ./pledge/host/store` rewrites them.

### The package manifest

A package directory holds `plugin.json`, the `ext.io/v1` manifest, and exactly the artifacts it lists
(`store.ManifestName`). A `package.json` is an ordinary file there: ship one as an artifact, or carry a Node
tree with its own. Manifests named `package.json`, as in releases before v0.4.0, are not read.

### Listing installed packages

`host/store` has two ways to enumerate a root. `List` and `Load` verify every package, hashing each
artifact, and fail closed on the first bad one. `ListUnverified` (also on `store.NewLayered`) reads
only each package's manifest, so its cost does not depend on artifact size, and reports packages it
could not read as `Check` values beside the good ones instead of failing the whole listing:

```go
packages, problems, err := s.ListUnverified()
for _, p := range packages {
    fmt.Println(p.Name(), p.Version(), p.Supports("example.read", "v1"), p.IsExecutable())
}
for _, c := range problems { // every c.Err is non-nil
    log.Printf("%s (%s): %v", c.ID, c.Directory, c.Err)
}
```

The result is **unverified**: use it to show what is installed, never to launch it. Content is checked
only by `Installed.Verify`, `host.Open` and `ArtifactPath`, against the manifest read at listing time,
and `host.Open` refuses a package whose content changed. With a 20,000-file tree package installed a
listing takes about 80 microseconds where `List` takes 1.7 s.

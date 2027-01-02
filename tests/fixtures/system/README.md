# src/ctx/system fixtures

The language-neutral contract of `src/ctx/system`: behaviour meant to be identical in Go, Swift, Java
and C# is written here as versioned data, and every binding runs it. Where a binding and a fixture
disagree, the fixture is right and the binding changes. The layout follows `tests/fixtures/web`.

```
tests/fixtures/system/
  codes.json              the error codes the fixtures use
  <area>/v<N>/cases.json  one file of cases per area and version
```

A change that alters an existing case makes a new `v<N+1>` directory, so a binding that has not
caught up keeps running the old one. A new case that old bindings already satisfy may join the
current version.

## Running them

| Language | Where | How |
| --- | --- | --- |
| Go | `fixtures_test.go` of each package, helper in `internal/fixtures` | `go test ./src/ctx/system/...` finds `tests/fixtures/system` by walking up |
| Swift | `Tests/*/FixtureTests.swift` under `pkg/ext-darwin/{act/clipboard,act/share,act/capture/surface,act/capture/audio,net}` (and `pkg/ext-darwin/Tests/ExtHostResourcesTests`) | `swift test --package-path pkg/ext-darwin/<path>` (macOS) |
| Java | `src/test/java/...` under `pkg/ext-android`, helper in `pkg/ext-android/fixtures/java` | `scripts/system-android.sh`, from the repository root |
| C# | `Tests/Fixtures.cs` of each `Ext.<Area>.Windows` library (`pkg/ext-windows/act/clipboard`, `pkg/ext-windows/act/capture/audio`) | Run the library's Windows test project; the same file lookup |

`EXT_SYSTEM_TESTDATA` points a runner at a copy elsewhere.

## Codes

Every case states the error code it expects, or `null` when the input is accepted. Each binding
keeps its native error type (a Go sentinel, a Swift enum, a Java exception, a C# kind) and maps it
to the code: `clipboard.Code(err)` in Go, `ClipboardError.code` in Swift, `ClipboardException.code`
in Java and `ClipboardException.Code` in C# (`ShareError.code`, `ShareException.kind()`, C# `AudioArgumentException.Code`
and `AudioException.Code` and so on in the other areas). The codes are the engine's vocabulary
(`docs/adr-architecture.md`, rule 3) plus the ones `codes.json` adds. Error text is never part of a
case.

## Areas

| Area | Versions | Run by |
| --- | --- | --- |
| `action` | v1 | Go (`src/ctx/system/service/action`, `src/ctx/action`) |
| `appleevent` | v1 | Go (`src/ctx/system/service/appleevent`), Swift (`pkg/ext-darwin`) |
| `audio` | v1 | Go (all sections); Swift, Java and C# (the playback packet rule) |
| `capability` | v1 | Go (`surface`, `inventory`, `audio`), Swift (`ExtNetwork`, `ExtHostResources`, `ExtSurface`), Java (`io.ext.kit.network`, `io.ext.resources`, `io.ext.kit.surface`), C# (`ClipboardStatus`, `AudioStatus`) |
| `clipboard` | v1 | Go, Swift, Java, C# |
| `host` | v1 | Swift, Java |
| `inventory` | v1 | Go (`src/ctx/system/service/inventory`) |
| `keyboard` | v1 | Swift, Java |
| `media` | v1 | Go (`src/ctx/system/capture/media`; its `desktop` section, `src/ctx/system/device/desktop`) |
| `network` | v1 | Swift, Java, C (`pkg/ext-linux/net`) |
| `pointer` | v1 | Go (`src/ctx/system/capture/pointer`), Swift (`pkg/ext-darwin`), C# (`pkg/ext-windows`) |
| `resolve` | v1 | C (`lib/ledger`), Go (`pkg/ext-go/cengine/ledger`) |
| `share` | v1 | Swift, Java |
| `surface` | v1 | Go, Swift, Java; `desktop.json`: Go (`src/ctx/system/device/desktop`), Swift (`ExtDesktop`), C# (`EXT.IO.Windows.Desktop`), C (`pkg/ext-linux/act/desktop/guest`) |
| `terminal` | v1 | C (`pkg/ext-linux/act/terminal`), Swift (`pkg/ext-darwin/act/terminal`), C# (`pkg/ext-windows/act/terminal`): the guests, through `scripts/terminal-cases.py`. [What it does](terminal/v1/README.md) |

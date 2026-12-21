# cgoengine

`github.com/webong/ext/pkg/ext-go/cgoengine` holds the cgo drivers of the C libraries in `lib/`, and
the compatibility entry point `cgoengine/pledge`. It carries no C and has no root package.

The Go API of each library is in [`cengine`](../cengine/README.md): `cengine/pledge` for the plugin
engine and `cengine/ledger` for the ledger, written against the library's interface and the same over
every driver. A driver here is a transport only. A program chooses it by importing it: its package
registers from `init` (`cengine/library.Register`), and each binding's `Default` takes it before
purego unless `EXT_ENGINE` names another driver.

| Package | What it is |
| --- | --- |
| [`pledge/linked`](pledge/linked) | lib/pledge's cgo driver (build tag `ext_pledge_cgo`). |
| [`ledger`](ledger) | lib/ledger's cgo driver (build tag `ext_ledger_cgo`). |
| [`pledge`](pledge) | The compatibility entry point: re-exports the `engine/plugin` data model and forwards `Open`, `OpenProcess`, the package store, trust, digests, sealing, `RunPackage` and `PrepareAdapter` to `cengine/pledge`, so a program that imported it keeps building. New code imports `cengine/pledge`. |
| [`pledge/examples/host`](pledge/examples/host/main.go) | The Go host of the cross-language host check: the engine through `cengine/pledge`, over the cgo driver it imports. |

The drivers name no library to link. Bring the engine into the project from its release and point
cgo at it:

```sh
ext bundle fetch -lib ext_pledge -driver cgo   # internal/extlib/pledge: include/ and lib/
CGO_CFLAGS="-I$PWD/internal/extlib/pledge/include -DEXT_PLEDGE_HOST_STATIC" \
CGO_LDFLAGS="-L$PWD/internal/extlib/pledge/lib/<goos>_<goarch> -lext_pledge_host_static -lpthread -lm" \
  go build -tags ext_pledge_cgo ./...
```

A shared library needs `-lext_pledge_host` (or its path) and no `-DEXT_PLEDGE_HOST_STATIC`; Linux adds
`-ldl` to a static link and Windows `-lbcrypt -ladvapi32 -lws2_32`. Inside this repository the
scripts give it `lib/pledge/include` and a CMake build of `lib/pledge`.

Without a cgo driver, `cengine/pledge` opens the engine's shared library through purego
(`EXT_PLEDGE_LIBRARY`, an embedded copy, or `ext-lib` beside the executable); `CGO_ENABLED=0` needs no
compiler but still needs that library. A missing library is an error, never a Go fallback.

## The direct binding is gone (2026-12-17)

Up to 2026-12-17, `cgoengine/pledge` built with the `ext_cengine` tag was a second, hand-written
binding that called the engine's functions directly through cgo, with engine-only APIs (`New`,
`NewWithBackend`, `NewProcess`, `NewLaunch`, `Host`, `Instances`, `Streams`, a C-dispatched `Guest`).
It was removed: every host now reaches the engine through its library interface, and the
`ext_cengine` and `ext_cengine_shared` tags do nothing. No product used the engine-only APIs. The
interface costs more per small call than the direct binding did (the engine hands each callback to a
waiting goroutine); see [`bench/drivers`](../bench/drivers/drivers_test.go).

## The package store

The installed-package host, store and command scope and the package helpers moved to
[`cengine/pledge`](../cengine/pledge/README.md#the-package-store) on 2026-12-17; this package's
package-level store, digest and trust functions forward to it.

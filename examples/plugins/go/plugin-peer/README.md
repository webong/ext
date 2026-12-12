# Publish an embedded Go capability

This Go host publishes `example.embedded/v1` with one operation, `status`.
It accepts exactly that operation and returns `{"owner":"go"}`. The
publisher owns and renews the registration until it exits.

## Run with released libraries

Download the platform archives and `checksums.txt` from
[ext-plugin v0.6.0](https://github.com/webong/ext/releases/tag/ext-plugin-v0.6.0)
and [ext-ledger v0.3.0](https://github.com/webong/ext/releases/tag/ext-ledger-v0.3.0).
Verify each archive against its checksum and unpack it. On macOS the archives
are named `ext-plugin-0.6.0-macos-universal.tar.gz` and
`ext-ledger-0.3.0-macos-universal.tar.gz`. With both unpacked in the current
directory, point the publisher at their shared libraries:

```sh
export EXT_PLUGIN_LIBRARY="$PWD/ext-plugin-0.6.0-macos-universal/lib/libext_plugin_host.2.dylib"
export EXT_LEDGER_LIBRARY="$PWD/ext-ledger-0.3.0-macos-universal/lib/libext_ledger.0.dylib"
```

On Linux choose `linux-x86_64` or `linux-aarch64` and use
`lib/libext_plugin_host.so.2` and `lib/libext_ledger.so.0` from those archives.
Set absolute paths so they still resolve after changing directories.

Run the publisher from the repository root with a file ledger path inside a
directory private to the current user:

```sh
work=$(mktemp -d)
go run ./examples/plugins/go/plugin-peer --ledger "$work/ledger"
```

To run the same publisher in a separate Go module, copy `main.go` to an empty
directory outside the checkout and run:

```sh
go mod init example.org/peer-publisher
go get github.com/webong/ext/pkg/ext-go/cengine@v0.4.0 \
  github.com/webong/ext/pkg/ext-go/cgoengine@v0.6.0
work=$(mktemp -d)
go run . --ledger "$work/ledger"
```

## Run from a source build

From the repository root, build both C libraries and then run the publisher:

```sh
cmake -S lib/plugin -B /tmp/ext-peer-plugin -DEXT_BUILD_SHARED=ON
cmake --build /tmp/ext-peer-plugin --target ext_plugin_host_shared
cmake -S lib/ledger -B /tmp/ext-peer-ledger -DEXT_LEDGER_SHARED=ON
cmake --build /tmp/ext-peer-ledger --target ext_ledger_shared
work=$(mktemp -d)
EXT_PLUGIN_LIBRARY=/tmp/ext-peer-plugin/libext_plugin_host.dylib \
EXT_LEDGER_LIBRARY=/tmp/ext-peer-ledger/libext_ledger.dylib \
  go run ./examples/plugins/go/plugin-peer --ledger "$work/ledger"
```

On Linux use `libext_plugin_host.so` and `libext_ledger.so`. A consumer uses the same ledger, the
identity `example/embedded-go` at revision `fixture-1`, and the contract,
version, and operation above. The [Swift fixture](../../../web/swift/peer-webview)
verifies and calls this Go publisher while publishing a capability of its own.

# Publish an embedded Go capability

This Go host publishes `example.embedded/v1` with one operation, `status`.
It accepts exactly that operation and returns `{"owner":"go"}`. The
publisher owns and renews the registration until it exits.

Build the C ledger and run the publisher from the repository root.
Use a file ledger path inside a directory private to the current user.

```sh
cmake -S lib/ledger -B /tmp/ext-peer-ledger -DEXT_LEDGER_SHARED=ON
cmake --build /tmp/ext-peer-ledger --target ext_ledger_shared
work=$(mktemp -d)
EXT_LEDGER_LIBRARY=/tmp/ext-peer-ledger/libext_ledger.dylib \
  go run ./examples/plugins/go/plugin-peer --ledger "$work/ledger"
```

On Linux use `libext_ledger.so`. A consumer uses the same ledger, the
identity `example/embedded-go` at revision `fixture-1`, and the contract,
version, and operation above. The [Swift fixture](../../../web/swift/peer-webview)
verifies and calls this Go publisher while publishing a capability of its own.

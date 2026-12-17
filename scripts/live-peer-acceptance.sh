#!/usr/bin/env bash
# Runtime acceptance: independent CLI and embedded hosts on C-owned peers.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
case "$(go env GOOS)" in darwin|linux) ;; *) echo 'Native live peers require macOS or Linux' >&2; exit 1;; esac
if [[ -n "${EXT_PEER_BUILD_DIR:-}" ]]; then
  build="$EXT_PEER_BUILD_DIR"; mkdir -p "$build"
else
  build=$(mktemp -d); trap 'rm -rf "$build"' EXIT
fi
build=$(cd "$build" && pwd -P)
cmake -S lib/pledge -B "$build/plugin" -DEXT_BUILD_SHARED=ON
cmake --build "$build/plugin" --target ext_pledge_host_shared ext_peer_test -j 4
cmake -S lib/ledger -B "$build/ledger" -DEXT_LEDGER_SHARED=ON
cmake --build "$build/ledger" --target ext_ledger_shared -j 4
suffix=so; if [[ "$(go env GOOS)" == darwin ]]; then suffix=dylib; fi
export EXT_PLEDGE_LIBRARY="$build/plugin/libext_pledge_host.$suffix"
export EXT_LEDGER_LIBRARY="$build/ledger/libext_ledger.$suffix"
export EXT_ACCEPTANCE_LIBRARY="$EXT_PLEDGE_LIBRARY"
[[ -f "$EXT_PLEDGE_LIBRARY" && -f "$EXT_LEDGER_LIBRARY" ]]
"$build/plugin/ext_peer_test" "$EXT_LEDGER_LIBRARY" "$build/native-peer-ledger"
go test ./pkg/ext-go/cengine/pledge/peer -count=1 -timeout=1m -json | python3 scripts/check-go-test-results.py \
 TestPeerPublishConnectAndDetach TestPeerHandshakeAndExpiredLease TestPeerNativeLifecycle TestPeerNativeWireAdmission TestPeerNativeLedgerForwarding TestPeerPublicationCollisionPreservesOwner
go test ./examples/plugins/go/plugin-peer -count=1 -timeout=1m -json | python3 scripts/check-go-test-results.py TestEmbeddedPeer
go test ./examples/plugins/go/selected-browser-peer -count=1 -timeout=1m -json | python3 scripts/check-go-test-results.py TestCPeerToBrowserNativePort
# Independent ext homes on the same machine: the C++ command's end-to-end peer test.
cli=$(bash scripts/build-ext-cli.sh "$build/cli")
sh bin/cmd/tests/e2e_peer.sh "$cli" "$repo/pkg/ext-python"

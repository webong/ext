#!/usr/bin/env bash
# runtime/linux/guests: the Linux platform guests: the network library and guest, the .NET ML library on
# Linux, and the Linux ONNX guest through CTN when EXT_ADAPTERS is given. (The Linux half of what was
# runtime/native/native; the steps are unchanged.) The ext-go modules and their native bindings are
# runtime/go/native; the products are the Base workflow (scripts/ci/jobs/base); lib/ledger's own tests,
# the private volume included, are engine/ledger.
. "$(dirname "$0")/../../lib.sh"

# The shared libraries of lib/pledge and lib/ledger that the guests below run through.
ci_ext_libraries

(
cmake -S pkg/ext-linux/net -B "$RUNNER_TEMP/ext-system-net"
cmake --build "$RUNNER_TEMP/ext-system-net"
ctest --test-dir "$RUNNER_TEMP/ext-system-net" --output-on-failure
(cd pkg/ext-linux/net/guest && go build -o "$RUNNER_TEMP/network-linux" .)
EXT_NETWORK_GUEST_BINARY="$RUNNER_TEMP/network-linux" go test ./tests/crosslang -run '^TestNetworkResourceGuest$' -count=1
)
ci_import_env

# Validate Linux ONNX guest through CTN
(
dotnet run --project pkg/ext-windows/int/model/Tests/EXT.IO.Windows.ML.Tests.csproj
if [ -n "${EXT_ADAPTERS:-}" ]; then
  cp -RL "$EXT_ADAPTERS/onnxruntime" "$RUNNER_TEMP/onnx-source"
  python3 "$RUNNER_TEMP/onnx-source/build.py" linux-x64 --output "$RUNNER_TEMP/onnx-guest"
  EXT_ONNX_GUEST_BINARY="$RUNNER_TEMP/onnx-guest/Ext.ML.Linux.Guest" go test ./src/ctn/internal/app -run '^TestModelRunThroughONNXGuest$' -count=1
fi
)
ci_import_env

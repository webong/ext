#!/usr/bin/env bash
# runtime/native/native: the native platform guests on each OS: the Linux network library and guest, the Windows
# network and clipboard guests, the .NET ML library, and the ONNX guests through CTN when EXT_ADAPTERS is given.
# The ext-go modules and their native bindings are runtime/go/native; the products are the Base workflow
# (scripts/ci/jobs/base); lib/ledger's own tests, the private volume included, are engine/ledger.
. "$(dirname "$0")/../../lib.sh"

# (action actions/checkout@v5)

# (action actions/setup-go@v6)

# (action actions/setup-dotnet@v5 if runner.os == 'Windows' || runner.os == 'Linux')

# The shared libraries of lib/pledge and lib/ledger that the guests below run through.
ci_ext_libraries

if [ "$RUNNER_OS" = Linux ]; then
(
cmake -S pkg/ext-linux/net -B "$RUNNER_TEMP/ext-system-net"
cmake --build "$RUNNER_TEMP/ext-system-net"
ctest --test-dir "$RUNNER_TEMP/ext-system-net" --output-on-failure
(cd pkg/ext-linux/net/guest && go build -o "$RUNNER_TEMP/network-linux" .)
EXT_NETWORK_GUEST_BINARY="$RUNNER_TEMP/network-linux" go test ./tests/crosslang -run '^TestNetworkResourceGuest$' -count=1
)
ci_import_env
fi

# Validate native ONNX guest through CTN
if [ "$RUNNER_OS" = Windows ]; then
(
ci_pwsh <<'PWSH'
if ($env:EXT_ADAPTERS) {
  Copy-Item -Recurse "$env:EXT_ADAPTERS/onnxruntime" "$env:RUNNER_TEMP/onnx-source"
  python "$env:RUNNER_TEMP/onnx-source/build.py" win-x64 --output "$env:RUNNER_TEMP/onnx-guest"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  $env:EXT_ONNX_GUEST_BINARY = Join-Path $env:RUNNER_TEMP 'onnx-guest/Ext.ML.Windows.Guest.exe'
  go test ./src/ctn/internal/app -run '^TestModelRunThroughONNXGuest$' -count=1
}
dotnet publish pkg/ext-windows/act/clipboard/Guest/Ext.System.Clipboard.Guest.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o "$env:RUNNER_TEMP/clipboard-guest"
$env:EXT_CLIPBOARD_GUEST_BINARY = Join-Path $env:RUNNER_TEMP 'clipboard-guest/Ext.System.Clipboard.Guest.exe'
go test ./src/ctx/internal/app -run '^TestWindowsClipboardGuestHandshake$' -count=1
dotnet publish pkg/ext-windows/net/Guest/Ext.System.Network.Guest.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o "$env:RUNNER_TEMP/network-guest"
$env:EXT_NETWORK_GUEST_BINARY = Join-Path $env:RUNNER_TEMP 'network-guest/Ext.System.Network.Guest.exe'
go test ./tests/crosslang -run '^TestNetworkResourceGuest$' -count=1
PWSH
)
ci_import_env
fi

# Validate Linux ONNX guest through CTN
if [ "$RUNNER_OS" = Linux ]; then
(
dotnet run --project pkg/ext-windows/int/model/Tests/Ext.ML.Windows.Tests.csproj
if [ -n "${EXT_ADAPTERS:-}" ]; then
  cp -RL "$EXT_ADAPTERS/onnxruntime" "$RUNNER_TEMP/onnx-source"
  python3 "$RUNNER_TEMP/onnx-source/build.py" linux-x64 --output "$RUNNER_TEMP/onnx-guest"
  EXT_ONNX_GUEST_BINARY="$RUNNER_TEMP/onnx-guest/Ext.ML.Linux.Guest" go test ./src/ctn/internal/app -run '^TestModelRunThroughONNXGuest$' -count=1
fi
)
ci_import_env
fi

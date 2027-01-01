#!/usr/bin/env bash
# runtime/windows/guests: the Windows platform guests: the network and clipboard guests, and the Windows
# ONNX guest through CTN when EXT_ADAPTERS is given. (The Windows half of what was
# runtime/native/native; the steps are unchanged.)
. "$(dirname "$0")/../../lib.sh"

# The shared libraries of lib/pledge and lib/ledger that the guests below run through.
ci_ext_libraries

# Validate native ONNX guest through CTN
(
ci_pwsh <<'PWSH'
if ($env:EXT_ADAPTERS) {
  Copy-Item -Recurse "$env:EXT_ADAPTERS/onnxruntime" "$env:RUNNER_TEMP/onnx-source"
  python "$env:RUNNER_TEMP/onnx-source/build.py" win-x64 --output "$env:RUNNER_TEMP/onnx-guest"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  $env:EXT_ONNX_GUEST_BINARY = Join-Path $env:RUNNER_TEMP 'onnx-guest/Ext.ML.Windows.Guest.exe'
  go test ./src/ctn/internal/app -run '^TestModelRunThroughONNXGuest$' -count=1
}
dotnet publish pkg/ext-windows/act/clipboard/Guest/EXT.IO.Windows.Clipboard.Guest.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o "$env:RUNNER_TEMP/clipboard-guest"
$env:EXT_CLIPBOARD_GUEST_BINARY = Join-Path $env:RUNNER_TEMP 'clipboard-guest/EXT.IO.Windows.Clipboard.Guest.exe'
go test ./src/ctx/internal/app -run '^TestWindowsClipboardGuestHandshake$' -count=1
dotnet publish pkg/ext-windows/net/Guest/EXT.IO.Windows.Network.Guest.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o "$env:RUNNER_TEMP/network-guest"
$env:EXT_NETWORK_GUEST_BINARY = Join-Path $env:RUNNER_TEMP 'network-guest/EXT.IO.Windows.Network.Guest.exe'
go test ./tests/crosslang -run '^TestNetworkResourceGuest$' -count=1
PWSH
)
ci_import_env

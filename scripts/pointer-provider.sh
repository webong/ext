#!/usr/bin/env bash
# Build and seal the native pointer provider, then run the same Ext host cases.
# No display grant is supplied; these cases never inject native input.
set -euo pipefail
cd "$(dirname "$0")/.."
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-pointer-provider.XXXXXX")"
trap 'rm -rf "$work"' EXIT
case "$(uname -s)" in
  Darwin)
    os=darwin
    guest=pkg/ext-darwin/act/capture/surface/PointerGuest
    swift build --disable-sandbox --package-path "$guest" -c release --product ExtPointerGuest
    binary="$(swift build --disable-sandbox --package-path "$guest" -c release --show-bin-path)/ExtPointerGuest"
    template="$guest/ext.json"
    library=libext_plugin_host.dylib
    ;;
  MINGW*|MSYS*|CYGWIN*)
    os=windows
    guest=pkg/ext-windows/act/capture/surface/PointerGuest
    dotnet publish "$guest/Ext.System.Pointer.Guest.csproj" -c Release -r win-x64 --self-contained true \
      -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o "$work/publish"
    binary="$work/publish/Ext.System.Pointer.Guest.exe"
    template="$guest/ext.json"
    library=ext_plugin_host.dll
    ;;
  *) echo 'pointer providers require macOS or Windows' >&2; exit 2 ;;
esac
case "$(uname -m)" in arm64|aarch64) arch=arm64 ;; x86_64|amd64) arch=amd64 ;; *) exit 2 ;; esac
if [[ -z "${EXT_PLUGIN_LIBRARY:-}" ]]; then
  cmake -S lib/plugin -B "$work/plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
  cmake --build "$work/plugin" --config Release --target ext_plugin_host_shared -j 4
  if [[ -f "$work/plugin/Release/$library" ]]; then export EXT_PLUGIN_LIBRARY="$work/plugin/Release/$library";
  else export EXT_PLUGIN_LIBRARY="$work/plugin/$library"; fi
fi
python3 scripts/release/pack-resource-guest.py "$template" "$binary" "$work/package" "$os" "$arch"
export EXT_POINTER_PACKAGE="$work/package"
if command -v cygpath >/dev/null 2>&1; then
  export EXT_POINTER_PACKAGE="$(cygpath -m "$EXT_POINTER_PACKAGE")" EXT_PLUGIN_LIBRARY="$(cygpath -m "$EXT_PLUGIN_LIBRARY")"
fi
go test ./src/ctx/system/capture/pointer
go test ./tests/crosslang -run '^TestPointerProviderThroughExtHost$' -count=1 -v

#!/usr/bin/env bash
# ext-windows release, build: test and pack the Windows native .NET libraries (EXT.IO.Windows.Audio,
# EXT.IO.Windows.Clipboard, EXT.IO.Windows.Surface, EXT.IO.Windows.Network, EXT.IO.Windows.Web, EXT.IO.Windows.ML), the Windows counterpart of the native
# code ext-ios and ext-android ship, plus private Ext clipboard, network, surface and terminal resource guests. Runs on Windows.
. "$(dirname "$0")/../../ci/jobs/lib.sh"

# Version
(
if [[ "${GITHUB_REF_TYPE}" == tag ]]; then version="${GITHUB_REF_NAME#ext-windows-v}"; else version="${INPUT_VERSION_DISPATCH:-}"; fi
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "version '$version' must look like 0.1.0" >&2; exit 1; }
echo "VERSION=$version" >>"$GITHUB_ENV"
)
ci_import_env

# Tests
(
set -euo pipefail
# The audio and clipboard tests skip, and say why, what needs a device or a clipboard.
dotnet run --project pkg/ext-windows/act/capture/audio/Tests/EXT.IO.Windows.Audio.Tests.csproj
dotnet run --project pkg/ext-windows/act/clipboard/Tests/EXT.IO.Windows.Clipboard.Tests.csproj
dotnet run --project pkg/ext-windows/act/capture/surface/Tests/EXT.IO.Windows.Surface.Tests.csproj
dotnet run --project pkg/ext-windows/net/Tests/EXT.IO.Windows.Network.Tests.csproj
dotnet run --project pkg/ext-windows/int/model/Tests/EXT.IO.Windows.ML.Tests.csproj
dotnet run --project pkg/ext-windows/web/Tests/EXT.IO.Windows.Web.Tests.csproj
)
ci_import_env

# Pack
(
set -euo pipefail
out="dist/ext-windows-$VERSION"
mkdir -p "$out"
for project in \
  pkg/ext-windows/act/capture/audio/EXT.IO.Windows.Audio.csproj \
  pkg/ext-windows/act/clipboard/EXT.IO.Windows.Clipboard.csproj \
  pkg/ext-windows/act/capture/surface/EXT.IO.Windows.Surface.csproj \
  pkg/ext-windows/net/EXT.IO.Windows.Network.csproj \
  pkg/ext-windows/web/EXT.IO.Windows.Web.csproj \
  pkg/ext-windows/int/model/EXT.IO.Windows.ML.csproj; do
  dotnet pack "$project" -c Release -p:Version="$VERSION" -o "$out"
done
[[ "$(ls "$out"/*.nupkg | wc -l)" -eq 6 ]] || { echo 'expected six packages' >&2; ls "$out" >&2; exit 1; }

# The clipboard mechanism also ships as a private Ext resource guest. The
# package has one self-contained executable and no public CLI entry point.
publish_dir="$out/clipboard-guest-publish"
dotnet publish pkg/ext-windows/act/clipboard/Guest/EXT.IO.Windows.Clipboard.Guest.csproj \
  -c Release -r win-x64 --self-contained true \
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
  -o "$publish_dir"
python3 scripts/release/pack-resource-guest.py \
  pkg/ext-windows/act/clipboard/Guest/ext.json \
  "$publish_dir/EXT.IO.Windows.Clipboard.Guest.exe" "$out/system.clipboard.windows" windows amd64
rm -rf "$out/system.clipboard.windows"
rm -rf "$publish_dir"

publish_dir="$out/network-guest-publish"
dotnet publish pkg/ext-windows/net/Guest/EXT.IO.Windows.Network.Guest.csproj \
  -c Release -r win-x64 --self-contained true \
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
  -o "$publish_dir"
python3 scripts/release/pack-resource-guest.py \
  pkg/ext-windows/net/Guest/ext.json \
  "$publish_dir/EXT.IO.Windows.Network.Guest.exe" "$out/system.network.windows" windows amd64
rm -rf "$out/system.network.windows"
rm -rf "$publish_dir"

# The surface guest carries the engine and the ledger of this commit, as their own releases build them.
pledge_version=$(sed -n 's/^project(ext_pledge VERSION \([0-9.]*\) .*/\1/p' lib/pledge/CMakeLists.txt)
ledger_version=$(sed -n 's/^project(ext_ledger VERSION \([0-9.]*\) .*/\1/p' lib/ledger/CMakeLists.txt)
bash scripts/ext-pledge-release.sh "$pledge_version" windows-x86_64 "$RUNNER_TEMP/pledge-release"
bash scripts/ext-ledger-release.sh "$ledger_version" windows-x86_64 "$RUNNER_TEMP/ledger-release"
pledge="$RUNNER_TEMP/pledge-release/stage/ext-pledge-$pledge_version-windows-x86_64/bin/ext_pledge_host.dll"
ledger="$RUNNER_TEMP/ledger-release/stage/ext-ledger-$ledger_version-windows-x86_64/bin/ext_ledger.dll"
publish_dir="$out/surface-guest-publish"
dotnet publish pkg/ext-windows/act/capture/surface/Guest/EXT.IO.Windows.Surface.Guest.csproj \
  -c Release -r win-x64 --self-contained true \
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
  -p:ExtPledgeLibrary="$(cygpath -m "$pledge")" -p:ExtLedgerLibrary="$(cygpath -m "$ledger")" \
  -o "$publish_dir"
python3 scripts/release/pack-resource-guest.py \
  pkg/ext-windows/act/capture/surface/Guest/ext.json \
  "$publish_dir/EXT.IO.Windows.Surface.Guest.exe" "$out/system.surface.windows" windows amd64
rm -rf "$out/system.surface.windows"
rm -rf "$publish_dir"

publish_dir="$out/terminal-guest-publish"
dotnet publish pkg/ext-windows/act/terminal/Guest/EXT.IO.Windows.Terminal.Guest.csproj \
  -c Release -r win-x64 --self-contained true \
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
  -p:ExtPledgeLibrary="$(cygpath -m "$pledge")" \
  -o "$publish_dir"
python3 scripts/release/pack-resource-guest.py \
  pkg/ext-windows/act/terminal/Guest/ext.json \
  "$publish_dir/EXT.IO.Windows.Terminal.Guest.exe" "$out/system.terminal.windows" windows amd64
rm -rf "$out/system.terminal.windows"
rm -rf "$publish_dir"

publish_dir="$out/pointer-guest-publish"
dotnet publish pkg/ext-windows/act/capture/surface/PointerGuest/EXT.IO.Windows.Pointer.Guest.csproj \
  -c Release -r win-x64 --self-contained true \
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
  -o "$publish_dir"
python3 scripts/release/pack-resource-guest.py \
  pkg/ext-windows/act/capture/surface/PointerGuest/ext.json \
  "$publish_dir/EXT.IO.Windows.Pointer.Guest.exe" "$out/system.pointer.windows" windows amd64
rm -rf "$out/system.pointer.windows"
rm -rf "$publish_dir"

publish_dir="$out/audio-guest-publish"
dotnet publish pkg/ext-windows/act/capture/audio/Guest/EXT.IO.Windows.Audio.Guest.csproj \
  -c Release -r win-x64 --self-contained true \
  -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true \
  -o "$publish_dir"
python3 scripts/release/pack-resource-guest.py \
  pkg/ext-windows/act/capture/audio/Guest/ext.json \
  "$publish_dir/EXT.IO.Windows.Audio.Guest.exe" "$out/system.audio.windows" windows amd64
rm -rf "$out/system.audio.windows"
rm -rf "$publish_dir"
)
ci_import_env

# Checksums
(
set -euo pipefail
cd "dist/ext-windows-$VERSION"
sha256sum *.nupkg *.snupkg *.zip | tee checksums.txt
)
ci_import_env

# Keep what this build ships: the workflow uploads release-out/ for the publish job.
(
mkdir -p release-out
cp -R "dist/ext-windows-$VERSION"/. release-out/
)

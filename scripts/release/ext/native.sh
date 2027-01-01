#!/usr/bin/env bash
# Build the canonical C engine from this CLI release's commit, never an unpinned
# downloaded engine. The common release workflow uploads release-out/.
. "$(dirname "$0")/../../ci/jobs/lib.sh"
(
version=$(sed -n 's/^project(ext_pledge VERSION \([0-9.]*\) .*/\1/p' lib/pledge/CMakeLists.txt)
platform=${MATRIX_PLATFORM:?native platform required}
build="$RUNNER_TEMP/ext-cli-engine"
bash scripts/ext-pledge-release.sh "$version" "$platform" "$build"
stage="$build/stage/ext-pledge-$version-$platform"
case "$platform" in
  macos-universal) library="$stage/lib/libext_pledge_host.dylib"; targets="darwin/amd64 darwin/arm64" ;;
  linux-x86_64) library="$stage/lib/libext_pledge_host.so"; targets="linux/amd64" ;;
  linux-aarch64) library="$stage/lib/libext_pledge_host.so"; targets="linux/arm64" ;;
  windows-x86_64) library="$stage/bin/ext_pledge_host.dll"; targets="windows/amd64" ;;
  windows-aarch64) library="$stage/bin/ext_pledge_host.dll"; targets="windows/arm64" ;;
  *) echo "unsupported CLI engine platform $platform" >&2; exit 1 ;;
esac
ledger_version=$(sed -n 's/^project(ext_ledger VERSION \([0-9.]*\) .*/\1/p' lib/ledger/CMakeLists.txt)
bash scripts/ext-ledger-release.sh "$ledger_version" "$platform" "$build/ledger-release"
ledger_stage="$build/ledger-release/stage/ext-ledger-$ledger_version-$platform"
case "$platform" in
  macos-universal) ledger="$ledger_stage/lib/libext_ledger.0.dylib" ;;
  linux-*) ledger="$ledger_stage/lib/libext_ledger.so.0" ;;
  windows-*) ledger="$ledger_stage/bin/ext_ledger.dll" ;;
esac
# Agenda, for the products that run workflows (CTX's approved actions); ext hands it to them as
# EXT_AGENDA_LIBRARY.
agenda_version=$(sed -n 's/^project(ext_agenda VERSION \([0-9.]*\) .*/\1/p' lib/agenda/CMakeLists.txt)
bash scripts/ext-agenda-release.sh "$agenda_version" "$platform" "$build/agenda-release"
agenda_stage="$build/agenda-release/stage/ext-agenda-$agenda_version-$platform"
case "$platform" in
  macos-universal) agenda="$agenda_stage/lib/libext_agenda.1.dylib" ;;
  linux-*) agenda="$agenda_stage/lib/libext_agenda.so.1" ;;
  windows-*) agenda="$agenda_stage/bin/ext_agenda.dll" ;;
esac
python=$(command -v python3 || command -v python)
for target in $targets; do
  "$python" scripts/stage-cli-engine.py stage "$library" "$target" "release-out/native/$target" --ledger "$ledger" --agenda "$agenda"
done
# The ext command itself, built natively for this platform from this commit (ext is C++; there is no
# cross-compilation). A macOS build is one universal binary that serves both darwin targets.
cli_version=${GITHUB_REF_NAME:-}
cli_version=${cli_version#ext-v}
cli_options="-DCMAKE_BUILD_TYPE=Release -DEXT_CLI_BUILD_TESTS=OFF -DEXT_VERSION=${cli_version:-0.1.0-dev}"
# The CLI's minimum macOS is pinned to the libraries' (11.0): left unset, it is the build machine's own.
[ "$platform" != macos-universal ] || cli_options="$cli_options -DCMAKE_OSX_ARCHITECTURES=x86_64;arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0"
# A release ext must be able to download over HTTPS, so configuring fails when libcurl is missing
# (EXT_CLI_REQUIRE_HTTPS) instead of building an ext that refuses remote archives.
cli_options="$cli_options -DEXT_CLI_REQUIRE_HTTPS=ON"
case "$platform" in
  linux-*)
    if ! pkg-config --exists libcurl 2>/dev/null; then sudo apt-get update -qq; sudo apt-get install -y -qq libcurl4-openssl-dev; fi ;;
  windows-*)
    # The runner's vcpkg provides libcurl, statically linked against the dynamic runtime like the engine.
    triplet=x64-windows-static-md; [ "$platform" != windows-aarch64 ] || triplet=arm64-windows-static-md
    "${VCPKG_INSTALLATION_ROOT:-C:/vcpkg}/vcpkg" install "curl:$triplet"
    cli_options="$cli_options -DCMAKE_TOOLCHAIN_FILE=${VCPKG_INSTALLATION_ROOT:-C:/vcpkg}/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=$triplet" ;;
esac
cmake -S bin/cmd -B "$build/cli" $cli_options
cmake --build "$build/cli" --target ext --config Release -j 4
case "$platform" in
  windows-*) cli="$build/cli/Release/ext.exe"; [ -f "$cli" ] || cli="$build/cli/ext.exe"; cli_name=ext.exe ;;
  *) cli="$build/cli/ext"; cli_name=ext ;;
esac
for target in $targets; do
  cp "$cli" "release-out/native/$target/$cli_name"
done
case "$platform" in
  linux-x86_64) guest_arch=amd64 ;;
  linux-aarch64) guest_arch=arm64 ;;
  *) guest_arch= ;;
esac
if [ -n "$guest_arch" ]; then
  (cd pkg/ext-linux/net/guest && CGO_ENABLED=1 go build -o "$build/network-linux" .)
  package="release-out/system.network.linux-$guest_arch"
  "$python" scripts/release/pack-resource-guest.py \
    pkg/ext-linux/net/guest/ext.json "$build/network-linux" "$package" linux "$guest_arch"
  rm -rf "$package"
  package="release-out/system.desktop.linux-$guest_arch"
  scripts/linux-desktop.sh "$package" "$guest_arch"
  rm -rf "$package"
  package="release-out/system.surface.linux-$guest_arch"
  scripts/linux-surface.sh "$package" "$guest_arch"
  rm -rf "$package"
  package="release-out/system.terminal.linux-$guest_arch"
  scripts/linux-terminal.sh "$package" "$guest_arch"
  rm -rf "$package"
fi
)
ci_import_env

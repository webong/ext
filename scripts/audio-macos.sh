#!/usr/bin/env bash
# Verify the sealed macOS audio guest through the canonical Ext process host.
set -euo pipefail
if [[ $# -ne 0 || "$(uname -s)" != Darwin ]]; then
  echo "usage: scripts/audio-macos.sh (macOS with Xcode)" >&2
  exit 2
fi
ext="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ext"
script_path="$ext/scripts/$(basename "$0")"
req_file="$ext/scripts/audio-macos.requirements.json"
if [[ -z "${EXT_AUDIO_MACOS_RESOLVED:-}" && -z "${DEVELOPER_DIR:-}" ]]; then
  ext_cmd="${EXT_BIN:-$(command -v ext || true)}"
  if [[ -n "$ext_cmd" && -f "$req_file" ]]; then
    if "$ext_cmd" package resolve --file "$req_file" --json >/dev/null 2>&1; then
      exec env EXT_AUDIO_MACOS_RESOLVED=1 "$ext_cmd" package resolve --file "$req_file" --exec -- "$script_path"
    fi
  fi
fi
work="$(mktemp -d /tmp/ext-audio-macos.XXXXXX)"
trap 'rm -rf -- "$work"' EXIT

if [[ -z "${EXT_PLEDGE_LIBRARY:-}" ]]; then
  cmake -S lib/pledge -B "$work/plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON >/dev/null
  cmake --build "$work/plugin" --target ext_pledge_host_shared -j 4 >/dev/null
  export EXT_PLEDGE_LIBRARY="$work/plugin/libext_pledge_host.dylib"
fi
export CLANG_MODULE_CACHE_PATH="$work/clang"
export SWIFTPM_MODULECACHE_OVERRIDE="$work/clang"
mkdir -p "$work/clang"
if [[ ! -d pkg/ext-darwin/Frameworks/CExtEngine.xcframework/macos-arm64_x86_64 ]]; then
  scripts/ext-darwin-xcframework.sh --platform macos >/dev/null
fi
if [[ ! -d pkg/ext-darwin/Frameworks/CExtLedger.xcframework/macos-arm64_x86_64 ]]; then
  scripts/ext-darwin-ledger-xcframework.sh --platform macos >/dev/null
fi

guest=pkg/ext-darwin/act/capture/audio/Guest
swift build --disable-sandbox --package-path "$guest" --scratch-path "$work/swift" --manifest-cache local -c release --product ExtAudioGuest
bin="$(swift build --disable-sandbox --package-path "$guest" --scratch-path "$work/swift" --manifest-cache local -c release --product ExtAudioGuest --show-bin-path)"
case "$(uname -m)" in
  arm64) guest_arch=arm64 ;;
  x86_64) guest_arch=amd64 ;;
  *) echo 'unsupported macOS guest architecture' >&2; exit 1 ;;
esac
export EXT_MACOS_AUDIO_PACKAGE="$work/system.audio.macos"
python3 scripts/release/pack-resource-guest.py "$guest/ext.json" "$bin/ExtAudioGuest" "$EXT_MACOS_AUDIO_PACKAGE" darwin "$guest_arch"
go test ./src/ctx/system/capture/audio -count=1
go test ./tests/crosslang -count=1 -run '^TestAudioNativeGuestThroughExtHost$' -v

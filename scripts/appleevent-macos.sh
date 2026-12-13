#!/usr/bin/env bash
# Build signed fixture apps and invoke owner-configured Apple Events through Ext.
# EXT_SIGN_IDENTITY must name an owner-approved macOS signing identity. The real
# run can prompt for Automation consent from the sender to its fixture receiver.
set -euo pipefail
[[ $# -eq 0 && "$(uname -s)" == Darwin ]] || { echo 'usage: EXT_SIGN_IDENTITY=<identity> scripts/appleevent-macos.sh' >&2; exit 2; }
: "${EXT_SIGN_IDENTITY:?set the owner signing identity for the native Apple Event fixture}"
ext="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ext"
work="${EXT_APPLE_EVENT_BUILD_DIR:-$(mktemp -d /tmp/ext-appleevent.XXXXXX)}"
mkdir -p "$work"
selected_pid=""
control_pid=""
cleanup() {
  [[ -z "$selected_pid" ]] || kill "$selected_pid" 2>/dev/null || true
  [[ -z "$control_pid" ]] || kill "$control_pid" 2>/dev/null || true
  [[ -n "${EXT_APPLE_EVENT_BUILD_DIR:-}" ]] || rm -rf -- "$work"
}
trap cleanup EXIT
export CLANG_MODULE_CACHE_PATH="$work/clang"
export SWIFTPM_MODULECACHE_OVERRIDE="$work/clang"
mkdir -p "$work/clang"
for name in CExtEngine CExtLedger; do
  [[ -d "pkg/ext-darwin/Frameworks/$name.xcframework/macos-arm64_x86_64" ]] || {
    if [[ "$name" == CExtEngine ]]; then scripts/ext-darwin-xcframework.sh --platform macos >/dev/null
    else scripts/ext-darwin-ledger-xcframework.sh --platform macos >/dev/null; fi
  }
done
if [[ -z "${EXT_PLUGIN_LIBRARY:-}" ]]; then
  cmake -S lib/plugin -B "$work/plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON >/dev/null
  cmake --build "$work/plugin" --target ext_plugin_host_shared -j 4 >/dev/null
  export EXT_PLUGIN_LIBRARY="$work/plugin/libext_plugin_host.dylib"
fi
if [[ -z "${EXT_LEDGER_LIBRARY:-}" ]]; then
  cmake -S lib/ledger -B "$work/ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=OFF >/dev/null
  cmake --build "$work/ledger" --target ext_ledger_shared -j 4 >/dev/null
  export EXT_LEDGER_LIBRARY="$work/ledger/libext_ledger.dylib"
fi
fixture=tests/crosslang/testdata/appleevent-swift
build=(swift build --disable-sandbox --package-path "$fixture" --scratch-path "$work/swift" --manifest-cache local -c release)
"${build[@]}"
binary="$("${build[@]}" --show-bin-path)/AppleEventFixture"
cat > "$work/automation.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?><!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>com.apple.security.automation.apple-events</key><true/></dict></plist>
PLIST
for role in receiver control publisher denied-publisher; do
  bundle="$work/$role.app"
  mkdir -p "$bundle/Contents/MacOS"
  cp "$binary" "$bundle/Contents/MacOS/AppleEventFixture"
  python3 - "$bundle/Contents/Info.plist" "$role" <<'PY'
import plistlib, sys
with open(sys.argv[1], 'wb') as output:
    plistlib.dump({'CFBundleExecutable':'AppleEventFixture', 'CFBundleIdentifier':'dev.ext.fixture.apple-event.'+sys.argv[2],
        'CFBundleName':'Ext Apple Event '+sys.argv[2], 'CFBundleVersion':'1', 'CFBundlePackageType':'APPL',
        'NSPrincipalClass':'NSApplication', 'LSUIElement':True, 'NSAppleEventsUsageDescription':'Verify owner-approved Ext commands against the dedicated Ext receiver fixture.'}, output)
PY
  signing=(codesign --force --options runtime --sign "$EXT_SIGN_IDENTITY")
  # A separate ad-hoc identity keeps the negative sender outside the owner's
  # signing team; same-team event delivery may be permitted without consent.
  if [[ "$role" == denied-publisher ]]; then signing=(codesign --force --options runtime --sign -); fi
  if [[ "$role" == publisher ]]; then signing+=(--entitlements "$work/automation.plist"); fi
  "${signing[@]}" "$bundle"
  codesign --verify --strict "$bundle"
done
start_receiver() {
  local role="$1" state="$2"
  open -n "$work/$role.app" --env "EXT_APPLE_EVENT_STATE=$state" --args receiver
  for _ in $(seq 1 100); do
    [[ ! -s "$state" ]] || break
    sleep 0.1
  done
  [[ -s "$state" ]] || { echo 'receiver did not start through LaunchServices' >&2; return 1; }
  python3 - "$state" <<'PYTHON'
import json, sys
print(json.load(open(sys.argv[1]))['pid'])
PYTHON
}
export EXT_APPLE_EVENT_SELECTED_STATE="$work/selected-state.json"
export EXT_APPLE_EVENT_CONTROL_STATE="$work/control-state.json"
rm -f "$EXT_APPLE_EVENT_SELECTED_STATE" "$EXT_APPLE_EVENT_CONTROL_STATE"
selected_pid="$(start_receiver receiver "$EXT_APPLE_EVENT_SELECTED_STATE")"
control_pid="$(start_receiver control "$EXT_APPLE_EVENT_CONTROL_STATE")"
export EXT_APPLE_EVENT_PUBLISHER="$work/publisher.app"
export EXT_APPLE_EVENT_DENIED_PUBLISHER="$work/denied-publisher.app"
export GOWORK="$ext/go.work"
sw_vers -productVersion
swift --version
go version
go test ./tests/crosslang -run '^TestNativeAppleEventCommandsThroughExt$' -count=1 -v

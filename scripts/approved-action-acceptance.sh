#!/usr/bin/env bash
# Generic approved-action acceptance. A real installer recipe is supplied by its
# adapter repository through EXT_ACTION_REQUEST, never fetched by Ext CI.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
if [[ -n ${EXT_APPROVED_BUILD_DIR:-} ]]; then
 mkdir -p "$EXT_APPROVED_BUILD_DIR"
 build=$(cd "$EXT_APPROVED_BUILD_DIR" && pwd -P)
else
 build=$(mktemp -d "${TMPDIR:-/tmp}/ext-approved-action.XXXXXX")
 trap 'rm -rf "$build"' EXIT
fi
for lib in plugin ledger agenda; do
 case "$lib" in
 plugin) variable=EXT_PLUGIN_LIBRARY; option=EXT_BUILD_SHARED; stem=ext_plugin_host; target=ext_plugin_host_shared;;
 ledger) variable=EXT_LEDGER_LIBRARY; option=EXT_LEDGER_SHARED; stem=ext_ledger; target=ext_ledger_shared;;
 agenda) variable=EXT_AGENDA_LIBRARY; option=EXT_AGENDA_SHARED; stem=ext_agenda; target=ext_agenda_shared;;
 esac
 if [[ -z ${!variable:-} ]]; then
  cmake -S "lib/$lib" -B "$build/$lib" -DCMAKE_BUILD_TYPE=Release "-D$option=ON"
  cmake --build "$build/$lib" --target "$target" --config Release -j 4
  found=""
  for file in "lib$stem.dylib" "lib$stem.so" "lib$stem.dll" "$stem.dll" "Release/$stem.dll"; do
   if [[ -f "$build/$lib/$file" ]]; then found="$build/$lib/$file"; break; fi
  done
  [[ -n "$found" ]] || { echo "missing $stem" >&2; exit 1; }
  export "$variable=$found"
 fi
done
suffix=""
[[ $(go env GOOS) != windows ]] || suffix=.exe
export EXT_APPROVED_HOST="$build/approved-action$suffix"
export EXT_APPROVED_GUEST="$build/artifact-guest$suffix"
CGO_ENABLED=0 go build -o "$EXT_APPROVED_HOST" ./examples/agenda/go/approved-action
CGO_ENABLED=0 go build -o "$EXT_APPROVED_GUEST" ./examples/agenda/go/artifact-guest
cases=(TestApprovedArtifact TestSnapshotInputs)
if [[ -n ${EXT_ACTION_REQUEST:-} ]]; then
 : "${EXT_ADAPTERS:?Real adapter acceptance requires EXT_ADAPTERS}"
 : "${EXT_ACTION_EFFECT_PATH:?Supply a file created by the disposable installation}"
 cases+=(TestApprovedAdapter)
fi
pattern=$(IFS='|'; echo "${cases[*]}")
go test ./examples/agenda/go/approved-action -run "^($pattern)$" -count=1 -timeout=5m -json |
 python3 scripts/check-go-test-results.py "${cases[@]}"

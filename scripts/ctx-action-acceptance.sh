#!/usr/bin/env bash
# Opt-in real adapter acceptance. Installs only a generated local wheel into a
# disposable virtualenv. Adapter preparation and native mechanics stay external.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
: "${EXT_ADAPTERS:?Set EXT_ADAPTERS to the caller-supplied adapter directory}"
adapters=$(cd "$EXT_ADAPTERS" && pwd -P)
[[ -f "$adapters/python/agenda_acceptance.py" ]] || { echo 'Missing Python action fixture' >&2; exit 1; }
build=${EXT_ACTION_BUILD_DIR:-$(mktemp -d "${TMPDIR:-/tmp}/ext-ctx-action.XXXXXX")}
mkdir -p "$build"
build=$(cd "$build" && pwd -P)
cmake -S lib/pledge -B "$build/plugin" -DEXT_BUILD_SHARED=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$build/plugin" --target ext_pledge_host_shared -j 4
cmake -S lib/ledger -B "$build/ledger" -DEXT_LEDGER_SHARED=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$build/ledger" -j 4
cmake -S lib/agenda -B "$build/agenda" -DEXT_AGENDA_SHARED=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$build/agenda" -j 4
find_library() {
 local stem=$1 dir=$2 candidate
 for candidate in "lib${stem}.dylib" "lib${stem}.so" "${stem}.dll" "Release/${stem}.dll"; do
  if [[ -f "$dir/$candidate" ]]; then printf '%s\n' "$dir/$candidate"; return; fi
 done
 echo "Missing $stem" >&2; return 1
}
export EXT_PLEDGE_LIBRARY=$(find_library ext_pledge_host "$build/plugin")
export EXT_LEDGER_LIBRARY=$(find_library ext_ledger "$build/ledger")
export EXT_AGENDA_LIBRARY=$(find_library ext_agenda "$build/agenda")
suffix=; [[ $(go env GOOS) != windows ]] || suffix=.exe
cli="$build/ext$suffix"
cp "$(bash scripts/build-ext-cli.sh "$build/cli")" "$cli"
mkdir -p "$build/ctx-package"
go build -o "$build/ctx-package/ctx-guest$suffix" ./src/ctx
python3 scripts/package-product.py ctx acceptance "$(go env GOOS)" "$(go env GOARCH)" "$build/ctx-package/ctx-guest$suffix"
# Fresh fixture even if builds are reused.
fixture_parent=$(mktemp -d "$build/run.XXXXXX")
python3 "$adapters/python/agenda_acceptance.py" --ext "$cli" --root "$fixture_parent/fixture" --action-contract > "$fixture_parent/fixture.json"
export EXT_HOME="$fixture_parent/fixture/ext-home"
export EXT_LEDGER_PATH="$fixture_parent/ledger"
"$cli" package pack "$build/ctx-package" --output "$fixture_parent/ctx.zip"
digest=$(python3 -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$fixture_parent/ctx.zip")
"$cli" package install "$fixture_parent/ctx.zip" --sha256 "$digest"
"$cli" package trust ext/ctx
"$cli" ctx action plan --installer python --request "$fixture_parent/fixture/request.json" > "$fixture_parent/plan.json"
run=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["proposal"]["run"])' "$fixture_parent/plan.json")
approval=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["approval_digest"])' "$fixture_parent/plan.json")
if "$cli" ctx action execute "$run"; then echo 'Unapproved action executed' >&2; exit 1; fi
if "$cli" ctx action approve "$run" wrong; then echo 'Wrong digest approved' >&2; exit 1; fi
"$cli" ctx action approve "$run" "$approval" > "$fixture_parent/approved.json"
"$cli" ctx action execute "$run" > "$fixture_parent/completed.json"
"$cli" package inventory --installer python --json > "$fixture_parent/inventory.json"
python3 - "$fixture_parent" <<'PY'
import json,sys
from pathlib import Path
p=Path(sys.argv[1]);state=json.loads((p/'completed.json').read_text())
assert state['state']=='completed',state
view=json.loads((p/'inventory.json').read_text())
rows=[r for i in view['installers'] for s in i['scopes'] for r in s['installations']]
assert any(r['package']=='ext-agenda-acceptance' and r['version']=='1.0.0' for r in rows),rows
f=Path(json.loads((p/'fixture.json').read_text())['effect']);s=f.stat()
(p/'effect.json').write_text(json.dumps([s.st_ino,s.st_mtime_ns]))
PY
"$cli" ctx action resume "$run" > "$fixture_parent/resumed.json"
"$cli" ctx action resume "$run" > "$fixture_parent/resumed-twice.json"
python3 - "$fixture_parent" <<'PY'
import json,sys
from pathlib import Path
p=Path(sys.argv[1]);f=Path(json.loads((p/'fixture.json').read_text())['effect']);s=f.stat()
assert [s.st_ino,s.st_mtime_ns]==json.loads((p/'effect.json').read_text()),'resume repeated install'
PY
go test ./src/ctx/action ./src/ctx/system/service/action -count=1 -json |
 python3 scripts/check-go-test-results.py TestApprovedActionWorkflow TestApprovedActionRefusesChangedEvidence TestApprovedActionProcessRecovery
# A second, independent environment exercises the public embedded-host API.
python3 "$adapters/python/agenda_acceptance.py" --ext "$cli" --root "$fixture_parent/embedded" --action-contract > "$fixture_parent/embedded.json"
EXT_HOME="$fixture_parent/embedded/ext-home" EXT_HOST_EXECUTABLE="$cli" \
 EXT_ACTION_REQUEST="$fixture_parent/embedded/request.json" EXT_ACTION_INSTALLER=python \
 go test ./src/ctx/action -run '^TestInstalledActionAcceptance$' -count=1 -timeout=5m -json | \
 python3 scripts/check-go-test-results.py TestInstalledActionAcceptance
printf 'CTX action acceptance passed; evidence: %s\n' "$fixture_parent"

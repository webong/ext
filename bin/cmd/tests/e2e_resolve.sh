#!/bin/sh
# End to end for "ext package claims" and "ext package resolve":
# - Read-only resolve creates no ledger files when none exist.
# - Trusted installer + claiming adapters populate inventory and claims via stdin.
# - The three #332 cases (keg-only JDK, Xcode with xcodebuild beside CLT, exact NDK 27.2.12479018
#   beside 28) resolve from the ledger with live path verification and zero system/installer mutation.
# - --file requirements and --exec bind only the child environment.
# - Deleting a binary on disk fails live verification (path-missing) without deleting the claim.
# - A failed or malformed claims run retains earlier claims.
#
#   tests/e2e_resolve.sh <ext-binary>
set -eu

EXT=$1

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-resolve.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
export EXT_HOME="$work/home"
export EXT_LEDGER_PATH="$work/ledger"
fails=0

expect() {
  label=$1 want=$2 out_has=$3 err_has=$4
  shift 4
  set +e
  "$EXT" "$@" >"$work/out" 2>"$work/err" </dev/null
  code=$?
  set -e
  if [ "$code" -ne "$want" ]; then
    echo "FAIL $label: exit $code, want $want"; sed 's/^/     /' "$work/out"; sed 's/^/     /' "$work/err"; fails=$((fails + 1)); return
  fi
  if [ -n "$out_has" ] && ! grep -qF -- "$out_has" "$work/out"; then
    echo "FAIL $label: stdout lacks '$out_has'"; sed 's/^/     /' "$work/out"; fails=$((fails + 1)); return
  fi
  if [ -n "$err_has" ] && ! grep -qF -- "$err_has" "$work/err"; then
    echo "FAIL $label: stderr lacks '$err_has'"; sed 's/^/     /' "$work/err"; fails=$((fails + 1)); return
  fi
  echo "ok   $label"
}

# 1. Read-only resolve on a brand-new home creates no ledger directory.
expect "resolve on empty ledger is unsatisfied" 1 '"status": "unsatisfied"' "" package resolve 'jdk>=17' --json
if [ -e "$EXT_LEDGER_PATH" ]; then
  echo "FAIL resolve created ledger directory on read-only query"; fails=$((fails + 1))
else
  echo "ok   resolve created no ledger files"
fi

# 2. Build synthetic tool roots on disk for live path & program verification.
tools="$work/tools"
mkdir -p "$tools/openjdk17/Home" "$tools/openjdk17/bin" \
         "$tools/xcode16/usr/bin" "$tools/clt16/usr/bin" \
         "$tools/ndk/27.2.12479018" "$tools/ndk/28.0.13004108"
for bin in "$tools/openjdk17/bin/java" "$tools/openjdk17/bin/javac" \
           "$tools/xcode16/usr/bin/xcodebuild" "$tools/clt16/usr/bin/clang"; do
  printf '#!/bin/sh\necho "ran %s"\n' "$(basename "$bin")" >"$bin"
  chmod 755 "$bin"
done
export FAKE_TOOLS="$tools"

sha_of() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
  else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

# 3. Package a fake installer adapter declaring `inventory` and a claiming adapter declaring `claims`.
inst_pkg="$work/inst_pkg"
mkdir -p "$inst_pkg"
cat >"$inst_pkg/fake-inst" <<'EOF'
#!/bin/sh
T="$FAKE_TOOLS"
cat <<JSON
{
  "version": 1,
  "scopes": [
    {"id": "prefix", "kind": "system", "location": "$T", "coverage": {"state": "complete"}, "observed_at": "2026-12-21T00:00:00Z"}
  ],
  "installations": [
    {"id": "formula/openjdk@17", "scope": "prefix", "kind": "formula", "package": "openjdk@17", "version": "17.0.13",
     "programs": ["$T/openjdk17/bin/java", "$T/openjdk17/bin/javac"],
     "attributes": {"linked": false, "root": "$T/openjdk17"}},
    {"id": "xcode/16.2", "scope": "prefix", "kind": "runtime", "package": "Xcode", "version": "16.2",
     "programs": ["$T/xcode16/usr/bin/xcodebuild"],
     "attributes": {"root": "$T/xcode16"}},
    {"id": "clt/16.3", "scope": "prefix", "kind": "runtime", "package": "CLT", "version": "16.3",
     "programs": ["$T/clt16/usr/bin/clang"],
     "attributes": {"root": "$T/clt16"}},
    {"id": "ndk;27.2.12479018", "scope": "prefix", "kind": "platform", "package": "ndk", "version": "27.2.12479018",
     "attributes": {"root": "$T/ndk/27.2.12479018"}},
    {"id": "ndk;28.0.13004108", "scope": "prefix", "kind": "platform", "package": "ndk", "version": "28.0.13004108",
     "attributes": {"root": "$T/ndk/28.0.13004108"}}
  ],
  "instances": []
}
JSON
EOF
chmod 755 "$inst_pkg/fake-inst"
cat >"$inst_pkg/ext.json" <<'EOF'
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"fakeinst","revision":""},
 "artifacts":[{"name":"main","path":"fake-inst","sha256":""}],
 "entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.adapter/2.0"]}],
 "contracts":[{"name":"ext.adapter","version":"2.0","operations":[{"name":"inventory"}]}]}
EOF

claim_pkg="$work/claim_pkg"
mkdir -p "$claim_pkg"
cat >"$claim_pkg/fake-claims" <<'EOF'
#!/bin/sh
case "${CLAIM_MODE:-ok}" in
  fail) echo "claim error" >&2; exit 4 ;;
  garbage) echo "not-json"; exit 0 ;;
esac
# Read inventory JSON from stdin and emit claims pointing to the actual ledger vertex IDs.
python3 -c '
import json, sys
inv = json.load(sys.stdin)
claims = []
for item in inv.get("installations", []):
    iid = item["id"]
    vid = item["vertex_id"]
    if iid == "formula/openjdk@17":
        claims.append({
            "id": "openjdk17",
            "installation": vid,
            "capability": "jdk",
            "version": "17.0.13",
            "binding": {
                "env": {"JAVA_HOME": "{root}/Home"},
                "path": ["{root}/bin"],
                "programs": {"java": "{root}/bin/java", "javac": "{root}/bin/javac"},
            },
        })
    elif iid == "xcode/16.2":
        claims.append({
            "id": "xcode16",
            "installation": vid,
            "capability": "xcode",
            "version": "16.2",
            "binding": {
                "env": {"DEVELOPER_DIR": "{root}"},
                "path": [],
                "programs": {"xcodebuild": "{root}/usr/bin/xcodebuild"},
            },
        })
    elif iid == "clt/16.3":
        claims.append({
            "id": "clt16",
            "installation": vid,
            "capability": "xcode",
            "version": "16.3",
            "binding": {
                "env": {"DEVELOPER_DIR": "{root}"},
                "path": [],
                "programs": {"clang": "{root}/usr/bin/clang"},
            },
        })
    elif iid == "ndk;27.2.12479018":
        claims.append({
            "id": "ndk27",
            "installation": vid,
            "capability": "android-ndk",
            "version": "27.2.12479018",
            "binding": {"env": {"ANDROID_NDK_ROOT": "{root}"}, "path": [], "programs": {}},
        })
    elif iid == "ndk;28.0.13004108":
        claims.append({
            "id": "ndk28",
            "installation": vid,
            "capability": "android-ndk",
            "version": "28.0.13004108",
            "binding": {"env": {"ANDROID_NDK_ROOT": "{root}"}, "path": [], "programs": {}},
        })
print(json.dumps({
    "version": 1,
    "coverage": {"state": "complete"},
    "observed_at": "2026-12-21T00:01:00Z",
    "claims": claims,
}))
'
EOF
chmod 755 "$claim_pkg/fake-claims"
cat >"$claim_pkg/ext.json" <<'EOF'
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"fakeclaims","revision":""},
 "artifacts":[{"name":"main","path":"fake-claims","sha256":""}],
 "entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.adapter/2.0"]}],
 "contracts":[{"name":"ext.adapter","version":"2.0","operations":[{"name":"claims"}]}]}
EOF

"$EXT" package pack "$inst_pkg" --output "$work/inst.zip" </dev/null >/dev/null
"$EXT" package install "$work/inst.zip" --sha256 "$(sha_of "$work/inst.zip")" </dev/null >/dev/null
"$EXT" package trust fakeinst </dev/null >/dev/null

"$EXT" package pack "$claim_pkg" --output "$work/claims.zip" </dev/null >/dev/null
"$EXT" package install "$work/claims.zip" --sha256 "$(sha_of "$work/claims.zip")" </dev/null >/dev/null

# Untrusted claiming adapter must not run.
expect "untrusted claims adapter listed as not runnable" 0 "not trusted or not runnable" "" package claims
expect "claims scan refuses untrusted adapter" 2 "" "not trusted or not runnable" package claims scan --adapter fakeclaims
"$EXT" package trust fakeclaims </dev/null >/dev/null

# Scan inventory then scan claims.
expect "inventory scan" 0 "observed the inventory of 1 of 1 installers" "" package inventory scan
expect "claims scan" 0 "observed claims of 1 of 1 adapters" "" package claims scan
expect "claims view lists jdk" 0 "openjdk17" "" package claims --adapter fakeclaims

# 4. Verify the three #332 cases.
expect "resolve keg-only jdk>=17" 0 "$tools/openjdk17/Home" "" package resolve 'jdk>=17' --json
expect "resolve xcode>=16.2:xcodebuild skips CLT" 0 "$tools/xcode16" "" package resolve 'xcode>=16.2:xcodebuild' --json
grep -q '"fakeclaims:clt16": "program-missing"' "$work/out" && echo "ok   CLT excluded as program-missing" || { echo "FAIL CLT not excluded"; cat "$work/out"; fails=$((fails + 1)); }
expect "resolve exact android-ndk=27.2.12479018" 0 "$tools/ndk/27.2.12479018" "" package resolve 'android-ndk=27.2.12479018' --json
grep -q '"fakeclaims:ndk28": "version-mismatch"' "$work/out" && echo "ok   NDK 28 excluded as version-mismatch" || { echo "FAIL NDK 28 not excluded"; cat "$work/out"; fails=$((fails + 1)); }

# 5. Policy flags: --require-pin returns ambiguous; --pin selects exact claim.
expect "require-pin yields ambiguous" 1 '"status": "ambiguous"' "" package resolve 'jdk>=17' --require-pin --json
expect "pin satisfies require-pin" 0 '"rule": "host-pin"' "" package resolve 'jdk>=17' --require-pin --pin fakeclaims:openjdk17 --json

# 6. Requirements file + --exec sets only the child environment.
cat >"$work/reqs.json" <<'EOF'
{
  "version": 1,
  "requirements": [
    {"capability": "jdk", "constraint": ">=17", "programs": ["java", "javac"]},
    {"capability": "android-ndk", "constraint": "=27.2.12479018"}
  ]
}
EOF
expect "resolve --file --exec injects child env only" 0 \
  "JH=$tools/openjdk17/Home NDK=$tools/ndk/27.2.12479018 J=ran java" "" \
  package resolve --file "$work/reqs.json" --exec -- \
  /bin/sh -c 'printf "JH=%s NDK=%s J=%s\n" "$JAVA_HOME" "$ANDROID_NDK_ROOT" "$(java)"'

# 6b. Repo's own requirements files resolve cleanly.
repo_scripts="$(cd "$(dirname "$0")/../../.." && pwd)/scripts"
if [ -f "$repo_scripts/ext-android-release.requirements.json" ]; then
  expect "repo android-release requirements file resolves" 0 \
    "NDK=$tools/ndk/27.2.12479018" "" \
    package resolve --file "$repo_scripts/ext-android-release.requirements.json" --exec -- \
    /bin/sh -c 'printf "NDK=%s\n" "$ANDROID_NDK_ROOT"'
fi
if [ -f "$repo_scripts/ext-android-media-device.requirements.json" ]; then
  expect "repo android-media-device requirements file resolves" 0 \
    "JH=$tools/openjdk17/Home" "" \
    package resolve --file "$repo_scripts/ext-android-media-device.requirements.json" --exec -- \
    /bin/sh -c 'printf "JH=%s\n" "$JAVA_HOME"'
fi
if [ -f "$repo_scripts/audio-macos.requirements.json" ]; then
  expect "repo audio-macos requirements file resolves" 0 \
    "DD=$tools/xcode16" "" \
    package resolve --file "$repo_scripts/audio-macos.requirements.json" --exec -- \
    /bin/sh -c 'printf "DD=%s\n" "$DEVELOPER_DIR"'
fi

# 7. Live path check: deleting javac fails resolution without deleting claim or running --exec.
rm -f "$tools/openjdk17/bin/javac"
expect "deleted javac fails live verification" 1 '"fakeclaims:openjdk17": "path-missing"' "" package resolve 'jdk>=17' --json
expect "exec refuses to run when unsatisfied" 1 "" "path-missing" package resolve 'jdk>=17' --exec -- /bin/echo should-not-run
expect "claim still retained in ledger after live miss" 0 "openjdk17" "" package claims --adapter fakeclaims

# 8. Failed and malformed claims runs retain earlier claims.
export CLAIM_MODE=fail
expect "failed claims scan keeps earlier claims" 0 "observed claims of 0 of 1 adapters" "claims unavailable for fakeclaims (io); earlier records kept" package claims scan
expect "claims view shows failure and retained claim" 0 "openjdk17" "" package claims --adapter fakeclaims
export CLAIM_MODE=garbage
expect "malformed claims scan rejected cleanly" 0 "observed claims of 0 of 1 adapters" "(invalid)" package claims scan
expect "retained claim survives malformed scan" 0 "openjdk17" "" package claims --adapter fakeclaims

if [ "$fails" -ne 0 ]; then
  echo "$fails failure(s)"
  exit 1
fi

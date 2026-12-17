#!/bin/sh
# End to end for "ext package inventory": a scripted installer adapter (an argv package that
# answers `inventory`) is installed, then scanned and read back. The scan runs only a trusted
# adapter, from a private copy of the bytes that were approved; a complete scope is replaced, a
# partial scope only adds, and a failed, malformed or oversized run records the failure and
# changes no record.
#
#   tests/e2e_inventory.sh <ext-binary>
set -eu

EXT=$1

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-inventory.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
export EXT_HOME="$work/home"
export EXT_LEDGER_PATH="$work/ledger"
pkg="$work/pkg"
mkdir -p "$pkg"
fails=0

expect() {
  label=$1 want=$2 out_has=$3 err_has=$4
  shift 4
  set +e
  "$EXT" "$@" >"$work/out" 2>"$work/err" </dev/null
  code=$?
  set -e
  if [ "$code" -ne "$want" ]; then
    echo "FAIL $label: exit $code, want $want"; sed 's/^/     /' "$work/err"; fails=$((fails + 1)); return
  fi
  if [ -n "$out_has" ] && ! grep -qF -- "$out_has" "$work/out"; then
    echo "FAIL $label: stdout lacks '$out_has'"; sed 's/^/     /' "$work/out"; fails=$((fails + 1)); return
  fi
  if [ -n "$err_has" ] && ! grep -qF -- "$err_has" "$work/err"; then
    echo "FAIL $label: stderr lacks '$err_has'"; sed 's/^/     /' "$work/err"; fails=$((fails + 1)); return
  fi
  echo "ok   $label"
}

# The view lacks (-) or has (+) a string.
view() {
  label=$1 sign=$2 text=$3
  shift 3
  "$EXT" package inventory "$@" >"$work/view" 2>&1 </dev/null || true
  if [ "$sign" = "+" ] && ! grep -qF -- "$text" "$work/view"; then
    echo "FAIL $label: view lacks '$text'"; sed 's/^/     /' "$work/view"; fails=$((fails + 1)); return
  fi
  if [ "$sign" = "-" ] && grep -qF -- "$text" "$work/view"; then
    echo "FAIL $label: view still has '$text'"; sed 's/^/     /' "$work/view"; fails=$((fails + 1)); return
  fi
  echo "ok   $label"
}

# What the adapter answers is chosen by $FAKE_MODE, which the scan passes on to it.
cat >"$pkg/ctx-fake" <<'EOF'
#!/bin/sh
scope() { printf '{"id":"s1","kind":"system","location":"/fake","coverage":{"state":"%s"},"observed_at":"2026-12-03T10:00:00Z"}' "$1"; }
item() { printf '{"id":"%s","scope":"s1","kind":"formula","package":"%s","version":"1","provenance":{"source":"fake/core"}}' "$1" "$1"; }
case "${FAKE_MODE:-}" in
  ab)      printf '{"version":1,"scopes":[%s],"installations":[%s,%s]}' "$(scope complete)" "$(item a)" "$(item b)" ;;
  a)       printf '{"version":1,"scopes":[%s],"installations":[%s]}' "$(scope complete)" "$(item a)" ;;
  partial) printf '{"version":1,"scopes":[%s],"installations":[%s]}' "$(scope partial)" "$(item c)" ;;
  fail)    echo "adapter broke" >&2; exit 3 ;;
  garbage) echo "not json" ;;
  huge)    head -c 5000000 /dev/zero | tr '\0' 'x' ;;
  *)       exit 9 ;;
esac
EOF
chmod 755 "$pkg/ctx-fake"
cat >"$pkg/ext.json" <<'EOF'
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"fakeinst","revision":""},
 "artifacts":[{"name":"main","path":"ctx-fake","sha256":""}],
 "entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.adapter/2.0"]}],
 "contracts":[{"name":"ext.adapter","version":"2.0","operations":[{"name":"inventory"}]}]}
EOF

"$EXT" package pack "$pkg" --output "$work/fake.zip" </dev/null >/dev/null
if command -v sha256sum >/dev/null 2>&1; then sha=$(sha256sum "$work/fake.zip" | cut -d' ' -f1)
else sha=$(shasum -a 256 "$work/fake.zip" | cut -d' ' -f1); fi
"$EXT" package install "$work/fake.zip" --sha256 "$sha" </dev/null >/dev/null

# Nothing runs until the package is trusted.
expect "an installed adapter is listed, not runnable" 0 "not trusted or not runnable" "" package inventory
expect "scan refuses an untrusted adapter" 2 "" "not trusted or not runnable" package inventory scan --installer fakeinst
expect "an unknown installer" 2 "" "no installed adapter nope declares inventory" package inventory --installer nope
expect "an unknown flag" 2 "" "usage: ext package inventory" package inventory --bogus
"$EXT" package trust fakeinst </dev/null >/dev/null

expect "not scanned yet" 0 "not scanned yet" "" package inventory
export FAKE_MODE=ab; expect "a complete scan" 0 "observed the inventory of 1 of 1 installers" "" package inventory scan
view "the view has a" + "    a  " --installer fakeinst
view "the view has b" + "    b  " --installer fakeinst
view "the view names the coverage" + "complete" --installer fakeinst
view "the view names the source" + "fake/core" --installer fakeinst
"$EXT" package inventory --installer fakeinst --json >"$work/json" </dev/null
grep -q '"runnable": true' "$work/json" && grep -q '"scanned": true' "$work/json" && echo "ok   the json view" || { echo "FAIL the json view"; cat "$work/json"; fails=$((fails + 1)); }
expect "the view of one scope" 0 "scope s1" "" package inventory --installer fakeinst --scope s1
view "another scope is empty" - "scope s1" --installer fakeinst --scope other

# A complete scan replaces the scope.
export FAKE_MODE=a; expect "a smaller complete scan" 0 "observed the inventory of 1 of 1" "" package inventory scan
view "b is gone after a complete scan" - "    b  " --installer fakeinst

# A partial scan only adds.
export FAKE_MODE=partial; expect "a partial scan" 0 "observed the inventory of 1 of 1" "" package inventory scan
view "a is kept by a partial scan" + "    a  " --installer fakeinst
view "c is added by a partial scan" + "    c  " --installer fakeinst
view "partial coverage is shown" + "partial" --installer fakeinst

# A failed run records the failure and changes no record.
export FAKE_MODE=fail; expect "a failing adapter" 0 "observed the inventory of 0 of 1" "inventory unavailable for fakeinst (io); earlier records kept" package inventory scan
view "the failure is shown" + "last scan failed" --installer fakeinst
view "a is kept after a failure" + "    a  " --installer fakeinst
view "c is kept after a failure" + "    c  " --installer fakeinst
export FAKE_MODE=garbage; expect "a malformed report" 0 "" "(invalid)" package inventory scan
export FAKE_MODE=huge; expect "an oversized report" 0 "" "(too_large)" package inventory scan
view "records survive both" + "    a  " --installer fakeinst

# What runs is what was approved: changing the installed bytes revokes the approval.
printf '#!/bin/sh\necho changed\n' >"$EXT_HOME/packages/fakeinst/ctx-fake"
export FAKE_MODE=ab; expect "a changed package is not run" 2 "" "not trusted or not runnable" package inventory scan --installer fakeinst
view "the view says it is not runnable" + '"runnable": false' --installer fakeinst --json

if [ "$fails" -ne 0 ]; then
  echo "$fails failure(s)"
  exit 1
fi

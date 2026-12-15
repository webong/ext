#!/bin/sh
# End to end for "ext source" and "ext bundle": a catalog is imported as a source, a
# package is installed from it by name (never trusted), the snapshot is refreshed and
# removed, and the same archive is installed through a bundle, then a bad pin is refused.
#
#   tests/e2e_source.sh <ext-binary>
set -eu

EXT=$1
PY=$(command -v python3) || { echo "e2e_source: python3 is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-source.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
fails=0

# expect <label> <exit> <stdout substring> <stderr substring> -- args...
expect() {
  label=$1 want=$2 out_has=$3 err_has=$4
  shift 5
  set +e
  "$EXT" "$@" >"$work/out" 2>"$work/err"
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

# A sealed package, installed into a catalog home that will be imported as a source.
pkg="$work/pkg"
mkdir -p "$pkg"
printf '#!/bin/sh\nexit 0\n' >"$pkg/tool"
chmod 755 "$pkg/tool"
if command -v sha256sum >/dev/null 2>&1; then sha=$(sha256sum "$pkg/tool" | cut -d' ' -f1)
else sha=$(shasum -a 256 "$pkg/tool" | cut -d' ' -f1); fi
cat >"$pkg/ext.json" <<EOF
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"example/tool","revision":"r1","version":"1.0.0"},
 "artifacts":[{"name":"executable","path":"tool","sha256":"$sha"}],
 "entrypoints":[{"name":"main","runtime":"process","artifact":"executable","protocols":["ext.io.pc/v1"]}],
 "contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run","progress":true}]}]}
EOF
EXT_HOME="$work/catalog-home" "$EXT" package install "$pkg" >/dev/null
catalog="$work/catalog-home/packages"

export EXT_HOME="$work/home"
expect "source usage" 2 "" "usage: ext source add" -- source
expect "invalid name" 2 "" "invalid source name" -- source inspect Bad_Name
expect "unknown source" 1 "" "source nope not found" -- source inspect nope
expect "empty catalog" 1 "" "catalog contains no packages" -- source import-catalog "$work/empty-dir"
expect "import-catalog" 0 "install: ext package install --source catalog-" "" -- source import-catalog "$catalog"
expect "import twice" 1 "" "already exists" -- source import-catalog "$catalog"
expect "source list" 0 "example/tool" "" -- source list
name=$(cut -f1 "$work/out")
expect "source inspect" 0 '"format_version":1' "" -- source inspect "$name"
expect "install --source" 0 "installed example/tool from source $name (not trusted)" "" -- package install --source "$name"
expect "source install is untrusted" 0 "untrusted" "" -- package list
expect "install --source again is idempotent" 0 "installed example/tool" "" -- package install --source "$name"
expect "source refresh" 0 "refresh source $name" "" -- source refresh "$name"
expect "add rejects http" 1 "" "HTTPS" -- source add web http://example.com/index.json
expect "add rejects credentials" 1 "" "HTTPS" -- source add web https://u:p@example.com/index.json
expect "add a local index" 0 "add source local" "" -- source add local "$EXT_HOME/source-archives/$(ls "$EXT_HOME/source-archives" | head -1)/$name/index.json"
expect "add twice" 1 "" "already exists" -- source add local "$work/x.json"
expect "remove" 0 "remove source local" "" -- source remove local
expect "remove source" 0 "remove source $name" "" -- source remove "$name"
expect "list is empty" 0 "" "" -- source list
[ ! -s "$work/out" ] || { echo "FAIL list is empty: $(cat "$work/out")"; fails=$((fails + 1)); }

# A bundle of the archive the import wrote.
archive=$(ls "$EXT_HOME"/source-archives/*/*/package.zip | head -1)
pin=$($PY -I - "$archive" <<'EOF'
import hashlib, sys
print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())
EOF
)
mkdir -p "$work/b"
cp "$archive" "$work/b/tool.zip"
"$EXT" package inspect example/tool >"$work/manifest.json"
target=$($PY -I -c 'import platform,sys; m=platform.machine(); print({"Darwin":"darwin","Linux":"linux"}[platform.system()]+"/"+{"x86_64":"amd64","AMD64":"amd64","arm64":"arm64","aarch64":"arm64"}[m])')
$PY -I - "$work" "$pin" "$target" <<'EOF'
import json, sys
work, pin, target = sys.argv[1:4]
manifest = json.load(open(work + "/manifest.json"))
def bundle(pin, name):
    json.dump({"apiVersion": "ext.bundle/v1", "target": target,
               "packages": [{"manifest": manifest, "archive": {"source": "tool.zip", "sha256": pin}}]},
              open(work + "/b/" + name, "w"))
bundle(pin, "bundle.json")
bundle("1" * 64, "bad.json")
EOF
export EXT_HOME="$work/bhome"
expect "bundle help" 0 "usage: ext bundle" "" -- bundle help
expect "bundle usage" 2 "" "usage: ext bundle" -- bundle plan
expect "bundle fetch is Go-only" 2 "" "only available in the Go ext" -- bundle fetch x
# Adapter dependency projection: an adapter's share dependency becomes a plain requirement.
$PY -I - "$work/b" "$target" <<'EOF'
import json, sys
dir, target = sys.argv[1:3]
def adapter(id, ops, meta=None, requires=None):
    m = {"apiVersion": "ext.io/v1", "kind": "package", "identity": {"id": id, "revision": "r-" + id, "version": "1.0.0"},
         "contracts": [{"name": "ext.adapter", "version": "2.0", "operations": [{"name": o} for o in ops]}],
         "artifacts": [{"name": "main", "path": "bin", "sha256": "a" * 64}],
         "entrypoints": [{"name": "main", "runtime": "argv", "artifact": "main", "protocols": ["ext.adapter/2.0"]}]}
    if meta: m["metadata"] = {"ctx.adapter/v1": meta}
    if requires: m["requires"] = requires
    return m
def bundle(name, pkgs):
    json.dump({"apiVersion": "ext.bundle/v1", "target": target,
               "packages": [{"manifest": p, "archive": {"source": "x.zip", "sha256": "b" * 64}} for p in pkgs]},
              open(dir + "/" + name, "w"))
base = adapter("zbase", ["share", "list"], {"share_spaces": ["profile"]})
legacy = adapter("legacy", ["list"], {"dependencies_darwin": ["profile:zbase@2.0"], "dependencies_linux": ["profile:zbase@2.0"]})
bundle("adapters.json", [base, legacy])
bundle("adapter-missing.json", [legacy])
bundle("adapter-mixed.json", [base, adapter("m", ["list"], {"share_dependencies": ["profile:zbase"], "dependencies_darwin": ["profile:zbase@2.0"]},
       [{"contract": {"name": "ext.adapter", "version": "2.0"}, "operation": "share", "provider": "zbase"}])])
EOF
expect "adapter share dependency is projected" 0 '"consumer":{"id":"legacy"' "" -- bundle plan "$work/b/adapters.json"
expect "adapter dependency needs its adapter" 1 "" "bundle adapter dependencies: no matching plugin: adapter legacy requires profile:zbase@2.0" -- bundle plan "$work/b/adapter-missing.json"
expect "adapter dependency forms cannot be mixed" 1 "" "mixes share_dependencies and legacy dependencies" -- bundle plan "$work/b/adapter-mixed.json"
expect "bundle plan" 0 '"digest":"' "" -- bundle plan "$work/b/bundle.json"
digest=$(sed 's/.*"digest":"\([0-9a-f]*\)".*/\1/' "$work/out")
expect "bundle inspect agrees" 0 "$digest" "" -- bundle inspect "$work/b/bundle.json"
expect "bad pin is refused" 1 "" "prepare example/tool" -- bundle install "$work/b/bad.json"
expect "nothing was published" 1 "" "" -- package inspect example/tool
expect "bundle install" 0 '"state":"complete"' "" -- bundle install "$work/b/bundle.json"
[ -f "$EXT_HOME/bundles/$digest.json" ] || { echo "FAIL journal missing"; fails=$((fails + 1)); }
expect "bundle installed the package" 0 "example/tool" "" -- package list
expect "bundle rerun resumes" 0 '"state":"complete"' "" -- bundle install "$work/b/bundle.json"
mkdir -p "$work/b/sub"
printf '{"x":1}' >"$work/b/sub/escape.json"
expect "bundle needs a valid file" 1 "" "ext: bundle:" -- bundle plan "$work/b/sub/escape.json"

[ $fails -eq 0 ] || { echo "$fails e2e_source check(s) failed" >&2; exit 1; }
echo "e2e_source passed"

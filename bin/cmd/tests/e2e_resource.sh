#!/bin/sh
# End to end for "ext resource" and "ext package install --manifest": a Python guest
# (on the pkg/ext-python SDK) serves ext.resource/v1 from a package whose manifest is
# not at the managed path. Discovery is offline and grants nothing; a live list, inspect
# and call run only once the package is trusted; errors keep their plugin codes.
#
#   tests/e2e_resource.sh <ext-binary> <ext-python-sdk-dir>
set -eu

EXT=$1
SDK=$2
PY=$(command -v python3) || { echo "e2e_resource: python3 is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-resource.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
export EXT_HOME="$work/home"
pkg="$work/pkg"
mkdir -p "$pkg"
fails=0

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

cat >"$pkg/guest" <<EOF
#!$PY
import os, sys
sys.path.insert(0, "$SDK")
from ext_io import plugin

ME = {"id": "example/resources", "revision": "r1", "version": "1.0.0"}

def ref(i):
    return {"provider": ME, "type": "example.record", "id": i}

def handler(contract, operation, payload):
    if contract == "example.record":
        r = payload["resource"]
        if r["id"] == "denied-on-call":
            raise plugin.RemoteError("denied", "resource no longer authorized")
        return "value:" + r["id"] + ":" + payload["input"]
    if operation == "inspect":
        r = payload["resource"]
        if r["id"] == "missing":
            raise plugin.RemoteError("not_found", "resource not found")
        schema = {"type": "object", "required": ["resource", "input"],
                  "properties": {"resource": {"type": "object", "additionalProperties": True},
                                 "input": {"type": "string"}}, "additionalProperties": False}
        return {"resource": r, "operations": [{"contract": {"name": "example.record", "version": "v1"},
                "operation": "read", "input": schema, "output": {"type": "string"}}]}
    cursor = payload.get("cursor")
    if cursor == "expired":
        raise plugin.RemoteError("expired", "continuation token expired")
    if cursor == "page2":
        return {"items": [ref("two")]}
    return {"items": [ref("one")], "next": "page2"}

plugin.serve_stdio(os.path.join(os.path.dirname(os.path.abspath(__file__)), "ext.json"), handler)
EOF
chmod 755 "$pkg/guest"
if command -v sha256sum >/dev/null 2>&1; then sha=$(sha256sum "$pkg/guest" | cut -d' ' -f1)
else sha=$(shasum -a 256 "$pkg/guest" | cut -d' ' -f1); fi
# The manifest is deliberately not at ext.json.
cat >"$pkg/package.json" <<EOF
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"example/resources","revision":"r1","version":"1.0.0"},
 "artifacts":[{"name":"executable","path":"guest","sha256":"$sha"}],
 "entrypoints":[{"name":"main","runtime":"process","artifact":"executable","protocols":["ext.io.pc/v1"]}],
 "contracts":[{"name":"ext.resource","version":"v1","operations":[{"name":"list"},{"name":"inspect"}]},
              {"name":"example.record","version":"v1","operations":[{"name":"read"}]}]}
EOF

expect "no providers yet" 0 "[]" "" -- resource providers
expect "install needs a manifest at the managed path" 1 "" "missing" -- package install "$pkg"
expect "manifest path must be a file" 1 "" "manifest" -- package install "$pkg" --manifest nope.json
expect "manifest path must be portable" 1 "" "manifest" -- package install "$pkg" --manifest ../package.json
expect "manifest needs a directory" 1 "" "local package directory" -- package install "$pkg/guest" --manifest package.json
expect "install --manifest" 0 "installed example/resources 1.0.0 (not trusted)" "" -- package install "$pkg" --manifest package.json
expect "providers (offline)" 0 '"observation":"manifest"' "" -- resource providers
expect "providers name the descriptor" 0 '"id":"example/resources"' "" -- resource providers
expect "usage" 2 "" "usage: ext resource" -- resource
expect "usage with too few arguments" 2 "" "usage: ext resource" -- resource list example/resources
expect "bad grant" 2 "" "dependency grant" -- resource list example/resources '{}' --allow-dependency '{"bad":1}'
expect "an untrusted provider is not launched" 1 "" "is not approved" -- resource list example/resources '{}'
expect "trust" 0 "trusted example/resources" "" -- package trust example/resources
expect "list" 0 '"next":"page2"' "" -- resource list example/resources '{}'
expect "list page 2" 0 '"id":"two"' "" -- resource list example/resources '{"cursor":"page2"}'
expect "domain error keeps its code" 1 "" "plugin: expired: continuation token expired" -- resource list example/resources '{"cursor":"expired"}'
resource='{"provider":{"id":"example/resources","revision":"r1","version":"1.0.0"},"type":"example.record","id":"one"}'
expect "inspect" 0 '"operation":"read"' "" -- resource inspect example/resources "{\"resource\":$resource}"
expect "inspect another provider's resource" 1 "" "does not match selected package" -- resource inspect example/resources '{"resource":{"provider":{"id":"example/resources","revision":"other","version":"1.0.0"},"type":"example.record","id":"one"}}'
missing=$(printf '%s' "$resource" | sed 's/"id":"one"/"id":"missing"/')
expect "inspect missing" 1 "" "plugin: not_found: resource not found" -- resource inspect example/resources "{\"resource\":$missing}"
call="{\"resource\":$resource,\"contract\":{\"name\":\"example.record\",\"version\":\"v1\"},\"operation\":\"read\",\"input\":\"name\"}"
expect "call" 0 '"value:one:name"' "" -- resource call example/resources "$call"
# The graph was published to the ledger, and its owner marked closed.
[ -f "$EXT_HOME/ledger/log" ] || { echo "FAIL the graph was not published to the ledger"; fails=$((fails + 1)); }
expect "graph migrate on that ledger" 0 '"copied_vertices":0' "" -- package graph migrate --store "$EXT_HOME/ledger"
expect "graph migrate needs a ledger" 1 "" "open existing Ledger" -- package graph migrate --store "$work"
expect "graph migrate usage" 2 "" "usage: ext package graph migrate" -- package graph
expect "call with a bad input type" 1 "" "resource.call.validate" -- resource call example/resources "$(printf '%s' "$call" | sed 's/"input":"name"/"input":42/')"
expect "call an operation the resource lacks" 1 "" "resource.call.validate" -- resource call example/resources "$(printf '%s' "$call" | sed 's/"read"/"write"/')"
expect "unknown provider" 1 "" "not_found" -- resource list example/nope '{}'
expect "untrust" 0 "no longer trusted" "" -- package untrust example/resources
expect "an untrusted provider stops being launched" 1 "" "is not approved" -- resource list example/resources '{}'

# --manifest keeps the normal install checks.
expect "install --manifest again fails" 1 "" "exists" -- package install "$pkg" --manifest package.json
sed 's/"revision":"r1"/"revision":"r2"/' "$pkg/package.json" >"$pkg/package.json.new" && mv "$pkg/package.json.new" "$pkg/package.json"
expect "upgrade --manifest" 0 "installed example/resources" "" -- package upgrade "$pkg" --manifest package.json
sed 's/"revision":"r2"/"revision":"r3"/' "$pkg/package.json" >"$pkg/ext.json"
expect "a package that already has ext.json" 1 "" "already contains" -- package upgrade "$pkg" --manifest package.json
# A plain install of the managed path takes only the files the manifest lists.
rm "$pkg/package.json"
expect "the managed path is a plain install" 0 "installed example/resources" "" -- package upgrade "$pkg" --manifest ext.json

[ $fails -eq 0 ] || { echo "$fails e2e_resource check(s) failed" >&2; exit 1; }
echo "e2e_resource passed"

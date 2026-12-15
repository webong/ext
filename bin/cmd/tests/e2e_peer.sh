#!/bin/sh
# End to end for "ext package serve", live peers, the ledger and the command-scope relay.
# A provider is served from one ext home; a consumer in another home can be trusted only
# while it is advertised through the shared ledger, and not after it stops. The relay
# forwards its arguments and input to a local broker.
#
#   tests/e2e_peer.sh <ext-binary> <ext-python-sdk-dir>
set -eu

EXT=$1
SDK=$2
PY=$(command -v python3) || { echo "e2e_peer: python3 is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-peer.XXXXXX")
serve_pid=""
broker_pid=""
trap '[ -z "$serve_pid" ] || kill "$serve_pid" 2>/dev/null; [ -z "$broker_pid" ] || kill "$broker_pid" 2>/dev/null; rm -rf "$work"' EXIT INT TERM
fails=0
export EXT_LEDGER_PATH="$work/ledger"

# expect <label> <exit> <stdout substring> <stderr substring> -- args...   (EXT_HOME as exported)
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

sha() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }

# The provider: a Python guest serving example.value/v1.
prov="$work/provider"
mkdir -p "$prov"
cat >"$prov/guest" <<EOS
#!$PY
import os, sys
sys.path.insert(0, "$SDK")
from ext_io import plugin

def handler(contract, operation, payload):
    return "value"

plugin.serve_stdio(os.path.join(os.path.dirname(os.path.abspath(__file__)), "ext.json"), handler)
EOS
chmod 755 "$prov/guest"
cat >"$prov/ext.json" <<EOS
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"example/provider","revision":"p1","version":"1.0.0"},
 "artifacts":[{"name":"executable","path":"guest","sha256":"$(sha "$prov/guest")"}],
 "entrypoints":[{"name":"main","runtime":"process","artifact":"executable","protocols":["ext.io.pc/v1"]}],
 "contracts":[{"name":"example.value","version":"v1","operations":[{"name":"read"}]}]}
EOS

# The consumer requires that provider and carries nothing that is run here.
cons="$work/consumer"
mkdir -p "$cons"
printf '#!/bin/sh\nexit 0\n' >"$cons/guest"
chmod 755 "$cons/guest"
cat >"$cons/ext.json" <<EOS
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"example/consumer","revision":"c1","version":"1.0.0"},
 "artifacts":[{"name":"executable","path":"guest","sha256":"$(sha "$cons/guest")"}],
 "entrypoints":[{"name":"main","runtime":"process","artifact":"executable","protocols":["ext.io.pc/v1"]}],
 "contracts":[{"name":"example.consumer","version":"v1","operations":[{"name":"read"}]}],
 "requires":[{"provider":"example/provider","contract":{"name":"example.value","version":"v1"},"operation":"read"}]}
EOS

serve_home="$work/serve-home"
client_home="$work/client-home"
export EXT_HOME="$serve_home"
expect "serve usage" 2 "" "usage: ext package serve" -- package serve
expect "serve needs a versioned contract" 2 "" "contract requires a name and exact version" -- package serve example/provider example.value
expect "install the provider" 0 "installed example/provider" "" -- package install "$prov"
expect "an unapproved provider is not served" 1 "" "is not approved" -- package serve example/provider example.value@v1
expect "trust the provider" 0 "trusted example/provider" "" -- package trust example/provider

export EXT_HOME="$client_home"
expect "install the consumer" 0 "installed example/consumer" "" -- package install "$cons"
expect "the consumer cannot be trusted without its provider" 1 "" "unresolved package dependencies" -- package trust example/consumer

# Serve in the background and wait until it says it is up.
EXT_HOME="$serve_home" "$EXT" package serve example/provider example.value@v1 >"$work/serve.out" 2>"$work/serve.err" &
serve_pid=$!
up=0
for _ in $(seq 1 100); do
  if grep -q '^serving example/provider example.value@v1' "$work/serve.out" 2>/dev/null; then up=1; break; fi
  kill -0 "$serve_pid" 2>/dev/null || break
  sleep 0.2
done
if [ $up -eq 1 ]; then echo "ok   serve is up"; else echo "FAIL serve did not come up"; sed 's/^/     /' "$work/serve.err"; fails=$((fails + 1)); fi

expect "the consumer is trusted while its provider is served" 0 "trusted example/consumer" "" -- package trust example/consumer
expect "graph migrate reads the shared ledger" 0 '"copied_vertices":0' "" -- package graph migrate --store "$EXT_LEDGER_PATH"

kill -INT "$serve_pid" 2>/dev/null || true
set +e
wait "$serve_pid"
code=$?
set -e
serve_pid=""
if [ "$code" -eq 0 ]; then echo "ok   serve stops on interrupt"; else echo "FAIL serve exit $code after interrupt"; sed 's/^/     /' "$work/serve.err"; fails=$((fails + 1)); fi

expect "untrust the consumer" 0 "" "" -- package untrust example/consumer
expect "the registration is withdrawn" 1 "" "unresolved package dependencies" -- package trust example/consumer

# The relay: ext inside a host's scope only forwards to its broker.
cat >"$work/broker.py" <<'EOS'
import base64, json, socket, sys
srv = socket.socket()
srv.bind(("127.0.0.1", 0))
srv.listen(4)
print(srv.getsockname()[1], flush=True)
conn, _ = srv.accept()
buf, dec = b"", json.JSONDecoder()
while True:
    buf += conn.recv(65536)
    try:
        request, _ = dec.raw_decode(buf.decode())
        break
    except ValueError:
        pass
open(sys.argv[1], "w").write(json.dumps(request, sort_keys=True))
data = base64.b64decode(request["request"].get("input", ""))
reply = {"exit": 3, "output": base64.b64encode(b"got:" + data).decode(), "error": base64.b64encode(b"bye\n").decode()}
conn.sendall((json.dumps(reply) + "\n").encode())
EOS
"$PY" "$work/broker.py" "$work/broker.got" >"$work/broker.port" &
broker_pid=$!
for _ in $(seq 1 50); do [ -s "$work/broker.port" ] && break; sleep 0.1; done
token=$("$PY" -c 'print("t" * 64)')
set +e
printf 'hello' | EXT_SCOPE_ADDR="127.0.0.1:$(cat "$work/broker.port")" EXT_SCOPE_TOKEN="$token" "$EXT" one "two words" >"$work/out" 2>"$work/err"
code=$?
set -e
broker_pid=""
[ "$code" -eq 3 ] && [ "$(cat "$work/out")" = "got:hello" ] && grep -q '^bye' "$work/err" \
  && grep -q '"args": \["one", "two words"\]' "$work/broker.got" \
  && echo "ok   relay forwards arguments and input" \
  || { echo "FAIL relay: exit $code"; cat "$work/out" "$work/err"; fails=$((fails + 1)); }
EXT_SCOPE_ADDR="127.0.0.1:1" EXT_SCOPE_TOKEN="short" "$EXT" x >"$work/out" 2>"$work/err" </dev/null && code=0 || code=$?
if [ "$code" -eq 1 ] && grep -q "invalid command broker endpoint" "$work/err"; then echo "ok   relay refuses a bad endpoint"
else echo "FAIL relay endpoint check: exit $code"; cat "$work/err"; fails=$((fails + 1)); fi

[ $fails -eq 0 ] || { echo "$fails e2e_peer check(s) failed" >&2; exit 1; }
echo "e2e_peer passed"

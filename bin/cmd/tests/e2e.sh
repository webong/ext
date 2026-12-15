#!/bin/sh
# End to end: the real ext binary, the real engine and a real guest process.
# Installs a sealed package that declares two commands, shows they do not run
# until trusted, trusts it, runs them (output, exit codes), then revokes and removes it.
#
#   tests/e2e.sh <ext-binary> <ext-python-sdk-dir>
#
# The guest is a Python script using the pkg/ext-python SDK, so no Go toolchain is needed.
set -eu

EXT=$1
SDK=$2
PY=$(command -v python3) || { echo "e2e: python3 is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
export EXT_HOME="$work/missing/parents/home"
pkg="$work/pkg"
outside="$work/outside"
mkdir -p "$pkg" "$outside"

cat >"$pkg/hello" <<EOF
#!$PY
import os, sys
sys.path.insert(0, "$SDK")
from ext_io import plugin

def handler(contract, operation, payload):
    call = plugin.current_call()
    if payload["command"] == "hi":
        call.progress(plugin.Progress.out(" ".join(payload["args"]) + "\n"))
        return {"exit": 0}
    if payload["command"] == "bye":
        call.progress(plugin.Progress.err("bye\n"))
        return {"exit": 4}
    if payload["command"] == "where":
        call.progress(plugin.Progress.out(payload["dir"] + "\n"))
        return {"exit": 0}
    if payload["command"] == "sleep":
        with open(payload["args"][0], "w") as f:
            f.write(str(os.getpid()))
        import time
        time.sleep(60)
        return {"exit": 0}
    raise plugin.RemoteError("unknown", "unknown command")

plugin.serve_stdio(os.path.join(os.path.dirname(os.path.abspath(__file__)), "ext.json"), handler)
EOF
chmod 755 "$pkg/hello"

if command -v sha256sum >/dev/null 2>&1; then sha=$(sha256sum "$pkg/hello" | cut -d' ' -f1)
else sha=$(shasum -a 256 "$pkg/hello" | cut -d' ' -f1); fi
cat >"$pkg/ext.json" <<EOF
{"apiVersion":"ext.io/v1","kind":"package",
 "metadata":{"ext.command/v1":{"commands":[{"name":"hi"},{"name":"bye"},{"name":"where"},{"name":"sleep"}]}},
 "identity":{"id":"example/hello","revision":"r1","version":"1.0.0"},
 "artifacts":[{"name":"executable","path":"hello","sha256":"$sha"}],
 "entrypoints":[{"name":"main","runtime":"process","artifact":"executable","protocols":["ext.io.pc/v1"]}],
 "contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run","progress":true}]}]}
EOF

fails=0
# expect <description> <exit> <stdout-substring> <stderr-substring> -- args...
expect() {
  desc=$1 want=$2 out_has=$3 err_has=$4
  shift 5
  code=0
  (cd "$outside" && "$EXT" "$@") >"$work/out" 2>"$work/err" || code=$?
  ok=1
  [ "$code" -eq "$want" ] || ok=0
  [ -z "$out_has" ] || grep -qF -- "$out_has" "$work/out" || ok=0
  [ -z "$err_has" ] || grep -qF -- "$err_has" "$work/err" || ok=0
  if [ $ok -eq 1 ]; then echo "ok   $desc"; else
    echo "FAIL $desc (exit $code, want $want)"; sed 's/^/  out: /' "$work/out"; sed 's/^/  err: /' "$work/err"
    fails=$((fails + 1))
  fi
}

expect "no packages: commands lists none" 0 "COMMAND" "" -- commands
expect "install does not trust" 0 "ext package trust example/hello" "" -- package install "$pkg"
expect "install twice is refused" 1 "" "install" -- package install "$pkg"
expect "list shows it untrusted" 0 "untrusted" "" -- package list
expect "an untrusted command does not run" 2 "" "unknown command" -- hi x
expect "commands explains why" 0 "" "declares commands but is not trusted" -- commands
expect "trust" 0 "trusted example/hello 1.0.0" "" -- package trust example/hello
expect "verify reports trust" 0 "trusted=true" "" -- package verify example/hello
expect "commands lists the package source" 0 "package" "" -- commands
expect "which names the source" 0 "hi: package 1.0.0 (chosen by default)" "" -- which hi
expect "plan resolves" 0 '"status":"ok"' "" -- package plan
expect "command output and exit 0" 0 "there world" "" -- hi there world
expect "stderr and a non-zero exit" 4 "" "bye" -- bye
expect "runs in the caller's directory" 0 "outside" "" -- where
# Interrupt: ext stops the guest and exits; nothing is left running.
(cd "$outside" && exec "$EXT" sleep "$work/pid") >"$work/out" 2>"$work/err" &
ext_pid=$!
i=0
while [ ! -s "$work/pid" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
guest_pid=$(cat "$work/pid" 2>/dev/null || echo 0)
if [ "$guest_pid" -gt 0 ] && kill -0 "$guest_pid" 2>/dev/null; then
  kill -INT "$ext_pid"
  code=0
  i=0
  while kill -0 "$ext_pid" 2>/dev/null && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
  if kill -0 "$ext_pid" 2>/dev/null; then
    echo "FAIL interrupt: ext is still running"; kill -KILL "$ext_pid" 2>/dev/null; fails=$((fails + 1))
  else
    wait "$ext_pid" || code=$?
    sleep 0.3
    if kill -0 "$guest_pid" 2>/dev/null; then
      echo "FAIL interrupt: the guest outlived ext"; kill -KILL "$guest_pid" 2>/dev/null; fails=$((fails + 1))
    elif [ "$code" -eq 0 ]; then
      echo "FAIL interrupt: ext exited 0"; fails=$((fails + 1))
    else
      echo "ok   interrupt stops the guest and ext (exit $code)"
    fi
  fi
else
  echo "FAIL interrupt: the guest never started"; kill -KILL "$ext_pid" 2>/dev/null; fails=$((fails + 1))
fi
expect "--source=builtin finds no builtin" 2 "" "no builtin source" -- --source=builtin hi
printf '{"sources":{"hi":"builtin"}}' >"$EXT_HOME/ext.json"
expect "a pin to a missing source fails" 2 "" "pinned to builtin" -- hi
printf '{"sourcez":{}}' >"$EXT_HOME/ext.json"
expect "a malformed config is refused" 1 "" "unknown field" -- commands
rm -f "$EXT_HOME/ext.json"
expect "untrust" 0 "no longer trusted" "" -- package untrust example/hello
expect "an untrusted command stops running" 2 "" "unknown command" -- hi x
expect "trust again" 0 "trusted example/hello" "" -- package trust example/hello
expect "remove" 0 "removed example/hello" "" -- package remove example/hello
expect "a removed command is gone" 2 "" "unknown command" -- hi x

[ $fails -eq 0 ] || { echo "$fails e2e check(s) failed" >&2; exit 1; }
echo "e2e passed"

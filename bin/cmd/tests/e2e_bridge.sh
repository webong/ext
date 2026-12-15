#!/bin/sh
# End to end for "ext bridge": a reviewed jsonline backend (a Python guest on the
# pkg/ext-python SDK) is served on standard input and output. Checks the handshake, a
# relayed call, a domain error, the allow list, an off-contract request, configuration
# review, the executable pin, interrupt, and that the backend dies with the bridge.
#
#   tests/e2e_bridge.sh <ext-binary> <ext-python-sdk-dir>
set -eu

EXT=$1
SDK=$2
PY=$(command -v python3) || { echo "e2e_bridge: python3 is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-bridge.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
fails=0
g="$work/guest"
mkdir -p "$g"

cat >"$g/guest" <<EOF
#!$PY
import os, sys
sys.path.insert(0, "$SDK")
from ext_io import plugin

def handler(contract, operation, payload):
    if operation == "echo":
        return {"echo": payload}
    if operation == "boom":
        raise plugin.RemoteError("not_found", "nothing here")
    if operation == "hang":
        import time
        time.sleep(60)
    if operation == "pid":
        return {"pid": os.getpid()}
    return None

plugin.serve_stdio(os.path.join(os.path.dirname(os.path.abspath(__file__)), "ext.json"), handler)
EOF
chmod 755 "$g/guest"
OPS='[{"name":"echo"},{"name":"boom"},{"name":"hang"},{"name":"pid"},{"name":"secret"}]'
cat >"$g/ext.json" <<EOF
{"apiVersion":"ext.io/v1","kind":"package","identity":{"id":"example/echo","revision":"r1","version":"1.0.0"},
 "artifacts":[{"name":"x","path":"guest","sha256":"$(printf '0%.0s' $(seq 64))"}],
 "entrypoints":[{"name":"main","runtime":"process","artifact":"x","protocols":["ext.io.pc/v1"]}],
 "contracts":[{"name":"example.echo","version":"v1","operations":$OPS}]}
EOF
if command -v sha256sum >/dev/null 2>&1; then sha=$(sha256sum "$g/guest" | cut -d' ' -f1)
else sha=$(shasum -a 256 "$g/guest" | cut -d' ' -f1); fi

# Configurations, derived from one good one.
"$PY" -I - "$work" "$g" "$sha" <<'EOF'
import copy, json, sys
work, g, sha = sys.argv[1:4]
ops = ["echo", "boom", "hang", "pid", "secret"]
good = {"apiVersion": "ext.bridge/v1",
        "descriptor": {"apiVersion": "ext.io.pc/v1", "identity": {"id": "example/echo", "revision": "r1", "version": "1.0.0"},
                       "contracts": [{"name": "example.echo", "version": "v1", "operations": [{"name": o} for o in ops]}]},
        "jsonline": {"executable": g + "/guest", "sha256": sha},
        "allow": [{"contract": {"name": "example.echo", "version": "v1"}, "operation": o} for o in ops if o != "secret"]}
def write(name, edit):
    c = copy.deepcopy(good)
    edit(c)
    json.dump(c, open(work + "/" + name + ".json", "w"))
write("good", lambda c: None)
write("badsha", lambda c: c["jsonline"].update(sha256="1" * 64))
write("badversion", lambda c: c.update(apiVersion="ext.bridge/v2"))
write("noallow", lambda c: c.update(allow=[]))
write("unknownkey", lambda c: c.update(extra=1))
write("relative", lambda c: c["jsonline"].update(executable="guest"))
write("dupenv", lambda c: c["jsonline"].update(environment=["A=1", "A=2"]))
write("grpc", lambda c: c.update(frontend="hashicorp-grpc"))
write("frontend", lambda c: c.update(frontend="smtp"))
open(work + "/garbage.json", "w").write("{")
EOF

# A session: sends the frames named by the python expression and prints the replies.
cat >"$work/session.py" <<'EOF'
import datetime, json, os, signal, subprocess, sys, time
exe, cfg, mode = sys.argv[1:4]
def deadline(s=20):
    return (datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=s)).strftime("%Y-%m-%dT%H:%M:%S.%fZ")
ME = {"id": "example/echo", "revision": "r1", "version": "1.0.0"}
def request(i, op, payload=None, contract="example.echo", plugin=ME):
    r = {"apiVersion": "ext.io.pc/v1", "id": i, "plugin": plugin, "contract": {"name": contract, "version": "v1"},
         "operation": op, "deadline": deadline()}
    if payload is not None:
        r["payload"] = payload
    return r
hello = {"apiVersion": "ext.io.pc/v1", "id": "hello", "plugin": {"id": "", "revision": ""},
         "contract": {"name": "", "version": ""}, "operation": "session.hello", "deadline": deadline()}
p = subprocess.Popen([exe, "bridge", "--config", cfg], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                     stderr=subprocess.PIPE, env={"PATH": os.environ["PATH"]})
def send(frame):
    p.stdin.write((json.dumps(frame) + "\n").encode()); p.stdin.flush()
def receive():
    return json.loads(p.stdout.readline().decode())
def alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False
def finish(expect_exit=None):
    try:
        code = p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill(); code = "timeout"
    return code, p.stderr.read().decode().strip()

if mode == "relay":
    send(hello); h = receive()
    assert h["id"] == "hello" and h["payload"]["identity"] == ME, h
    send(request("a1", "echo", {"x": [1, "<&>"]})); r = receive()
    assert r == {"apiVersion": "ext.io.pc/v1", "id": "a1", "payload": {"echo": {"x": [1, "<&>"]}}}, r
    send(request("a2", "boom")); r = receive()
    assert r["error"] == {"code": "not_found", "message": "nothing here"}, r
    send(request("a3", "secret")); r = receive()
    assert r["error"]["code"] == "permission_denied", r
    send(request("a4", "nope")); r = receive()
    assert r["error"]["code"] == "invalid_request", r
    send(request("a5", "echo", plugin={"id": "other", "revision": "r1"})); r = receive()
    assert r["error"]["code"] == "invalid_request", r
    send(request("a6", "echo", contract="example.other")); r = receive()
    assert r["error"]["code"] == "invalid_request", r
    p.stdin.close()
    code, err = finish()
    assert code == 0 and err == "", (code, err)
elif mode in ("eof-kill", "kill9"):
    send(hello); receive(); send(request("a1", "pid")); pid = receive()["payload"]["pid"]
    assert alive(pid)
    if mode == "kill9":
        p.kill()
    else:
        p.stdin.close()
    finish()
    for _ in range(50):
        if not alive(pid):
            break
        time.sleep(0.1)
    assert not alive(pid), "the backend outlived the bridge"
elif mode == "interrupt":
    send(hello); receive(); send(request("a1", "hang")); time.sleep(1)
    p.send_signal(signal.SIGINT)
    code, err = finish()
    assert code == 1 and "context canceled" in err, (code, err)
elif mode == "first-frame":
    send(request("a1", "echo"))
    code, err = finish()
    assert code == 1 and "invalid plugin contract" in err, (code, err)
else:
    sys.exit("unknown mode")
EOF

check() { # <label> <mode> <config>
  if "$PY" -I "$work/session.py" "$EXT" "$work/$3.json" "$2" >"$work/out" 2>&1; then echo "ok   $1"
  else echo "FAIL $1"; sed 's/^/     /' "$work/out"; fails=$((fails + 1)); fi
}
# expect <label> <exit> <stderr substring> <config>
expect() {
  set +e
  "$EXT" bridge --config "$work/$4.json" </dev/null >"$work/out" 2>"$work/err"
  code=$?
  set -e
  if [ "$code" -eq "$2" ] && grep -qF -- "$3" "$work/err"; then echo "ok   $1"
  else echo "FAIL $1: exit $code, want $2, stderr: $(cat "$work/err")"; fails=$((fails + 1)); fi
}

check "relay: handshake, call, error, allow list, off-contract" relay good
check "the first frame must be the hello" first-frame good
check "the backend stops when the host disconnects" eof-kill good
check "the backend stops when the bridge is killed" kill9 good
check "interrupt cancels a call in flight" interrupt good
expect "a changed executable is refused" 1 "plugin admission denied" badsha
expect "an unknown configuration version" 1 "invalid plugin contract" badversion
expect "an empty allow list" 1 "invalid plugin contract" noallow
expect "an unknown configuration field" 1 "invalid plugin contract" unknownkey
expect "a relative executable" 1 "invalid plugin contract" relative
expect "a duplicate environment variable" 1 "invalid plugin contract" dupenv
expect "malformed configuration" 1 "invalid plugin contract" garbage
expect "an unknown frontend" 1 "unsupported plugin operation" frontend
expect "a HashiCorp frontend is served by ext-hashicorp-bridge" 1 "ext-hashicorp-bridge" grpc
set +e
"$EXT" bridge </dev/null >/dev/null 2>"$work/err"; code=$?
set -e
if [ "$code" -eq 1 ] && grep -qF "invalid plugin contract" "$work/err"; then echo "ok   --config is required"
else echo "FAIL --config is required: $code"; fails=$((fails + 1)); fi

[ $fails -eq 0 ] || { echo "$fails e2e_bridge check(s) failed" >&2; exit 1; }
echo "e2e_bridge passed"

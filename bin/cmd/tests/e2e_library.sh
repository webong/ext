#!/bin/sh
# Reading .tar.gz archives and bringing in a pinned library: gzip and tar decoding checked against
# Python's, a library laid out for a Go project and a shared library placed in a cache, both from a
# local TLS origin, the SHA-256 pin, the archive cache, and what is refused.
#
#   tests/e2e_library.sh <library-tool> [ext]
set -eu

TOOL=$1
EXT=${2:-}
PY=$(command -v python3) || { echo "e2e_library: python3 is required" >&2; exit 77; }
command -v openssl >/dev/null 2>&1 || { echo "e2e_library: openssl is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-library.XXXXXX")
server=""
trap '[ -z "$server" ] || kill "$server" 2>/dev/null; rm -rf "$work"' EXIT INT TERM
fails=0
mkdir -p "$work/www"

fail() { echo "FAIL $1"; fails=$((fails + 1)); }
ok() { echo "ok   $1"; }
# expect <label> <want exit 0|1> <command...>: runs the command, stderr to $work/err
expect() {
  label=$1 want=$2; shift 2
  set +e; "$@" >"$work/out" 2>"$work/err"; code=$?; set -e
  if [ "$want" = 0 ] && [ "$code" -ne 0 ]; then fail "$label: exit $code: $(cat "$work/err")"; return 1; fi
  if [ "$want" != 0 ] && [ "$code" -eq 0 ]; then fail "$label: succeeded"; return 1; fi
  ok "$label"
}

"$PY" -I - "$work" <<'EOF'
import gzip, hashlib, io, json, os, sys, tarfile, zlib
work = sys.argv[1]
os.chdir(work)
def add(t, name, data, mode=0o644, **kw):
    i = tarfile.TarInfo(name); i.size = len(data); i.mode = mode
    for k, v in kw.items(): setattr(i, k, v)
    t.addfile(i, io.BytesIO(data))
def archive(path, fmt=tarfile.GNU_FORMAT, level=9, extra=None):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=fmt) as t:
        d = tarfile.TarInfo("lib-1.0"); d.type = tarfile.DIRTYPE; d.mode = 0o755; t.addfile(d)
        add(t, "lib-1.0/include/lib.h", b"#define L 1\n")
        add(t, "lib-1.0/include/sub/deep.h", b"#define D 2\n")
        add(t, "lib-1.0/lib/liblib.a", os.urandom(3000) + b"A" * 50000)
        add(t, "lib-1.0/lib/liblib.so", bytes(range(256)) * 400, 0o755)
        add(t, "lib-1.0/go/a.go", b"// translated\n\npackage ccgo\n")
        add(t, "lib-1.0/go/a_test.go", b"package ccgo\n")
        add(t, "lib-1.0/long/" + "n" * 90 + "/" + "m" * 90 + "/file.txt", b"long name\n")
        add(t, "other/ignored.txt", b"x")
        l = tarfile.TarInfo("lib-1.0/lib/liblib.1.so"); l.type = tarfile.SYMTYPE; l.linkname = "liblib.so"; t.addfile(l)
        if extra: extra(t)
    raw = buf.getvalue()
    open(path, "wb").write(gzip.compress(raw, compresslevel=level, mtime=0))
    return hashlib.sha256(open(path, "rb").read()).hexdigest()
a = archive("www/a.tar.gz")
archive("www/pax.tar.gz", fmt=tarfile.PAX_FORMAT)
archive("www/fast.tar.gz", level=1)
def traversal(t): add(t, "lib-1.0/../escape.txt", b"no")
def hardlink(t):
    l = tarfile.TarInfo("lib-1.0/hard"); l.type = tarfile.LNKTYPE; l.linkname = "lib-1.0/include/lib.h"; t.addfile(l)
evil = archive("www/evil.tar.gz", extra=traversal)
hard = archive("www/hard.tar.gz", extra=hardlink)
# A stored-only gzip stream, a truncated one and a corrupted checksum.
raw = tarfile.open
open("www/stored.gz", "wb").write(gzip.compress(b"stored block " * 100, compresslevel=0, mtime=0))
good = gzip.compress(os.urandom(70000) + b"z" * 300000, mtime=0)
open("www/good.gz", "wb").write(good)
open("www/truncated.gz", "wb").write(good[:-20])
bad = bytearray(good); bad[-6] ^= 0xFF
open("www/badcrc.gz", "wb").write(bytes(bad))
open("www/multi.gz", "wb").write(gzip.compress(b"first ", mtime=0) + gzip.compress(b"second", mtime=0))
def citation(name, sha, url, root="lib-1.0"):
    c = {"schema": "ext.library.citation/v1", "library": "ext_lib", "version": "1.0.0", "assets": [{
        "targets": ["linux/amd64", "darwin/arm64"], "url": url, "sha256": sha, "root": root,
        "drivers": {"cgo": {"include": "include", "static": "lib/liblib.a", "cflags": ["-DLIB_STATIC"], "ldflags": ["-lm"]},
                    "purego": {"shared": "lib/liblib.so"}, "c2go": {"go": "go"}}}]}
    json.dump(c, open(name, "w"))
json.dump({"a": a, "evil": evil, "hard": hard}, open("sums.json", "w"))
EOF

# --- gzip and tar decoding against Python's
for f in good stored multi; do
  "$TOOL" gunzip "$work/www/$f.gz" "$work/$f.out" 2>"$work/err" || fail "gunzip $f: $(cat "$work/err")"
  "$PY" -I -c "import gzip,sys; sys.exit(0 if gzip.open(sys.argv[1]).read()==open(sys.argv[2],'rb').read() else 1)" "$work/www/$f.gz" "$work/$f.out" \
    && ok "gunzip $f matches" || fail "gunzip $f differs"
done
expect "a truncated gzip is refused" 1 "$TOOL" gunzip "$work/www/truncated.gz" "$work/t.out"
expect "a bad checksum is refused" 1 "$TOOL" gunzip "$work/www/badcrc.gz" "$work/t.out"
grep -q "checksum" "$work/err" || fail "bad checksum message: $(cat "$work/err")"
for f in a pax fast; do
  "$TOOL" list "$work/www/$f.tar.gz" lib-1.0 | sort >"$work/list.$f"
  [ "$f" = a ] || cmp -s "$work/list.a" "$work/list.$f" || fail "listing of $f differs from a"
done
grep -q "^include/lib.h 12$" "$work/list.a" && grep -q "^lib/liblib.so 102400$" "$work/list.a" && ok "listing keeps files under the root" || fail "listing: $(cat "$work/list.a")"
grep -q "ignored.txt" "$work/list.a" && fail "a file outside the root was listed"
grep -q "liblib.1.so" "$work/list.a" && fail "a symbolic link was listed"
grep -q "file.txt 10" "$work/list.a" && ok "long names are read" || fail "long names"
expect "a path that leaves the archive is refused" 1 "$TOOL" list "$work/www/evil.tar.gz" lib-1.0
expect "a hard link is refused" 1 "$TOOL" list "$work/www/hard.tar.gz" lib-1.0

# --- a local TLS origin
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$work/key.pem" -out "$work/cert.pem" -days 2 \
  -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" >/dev/null 2>&1 || exit 77
cat >"$work/server.py" <<'EOF'
import http.server, ssl, sys
www, cert, key, portfile = sys.argv[1:5]
class H(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k): super().__init__(*a, directory=www, **k)
    def log_message(self, *a): pass
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain(cert, key)
s.socket = ctx.wrap_socket(s.socket, server_side=True)
open(portfile, "w").write(str(s.server_address[1]))
s.serve_forever()
EOF
"$PY" -I "$work/server.py" "$work/www" "$work/cert.pem" "$work/key.pem" "$work/port" &
server=$!
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do [ -s "$work/port" ] && break; sleep 0.25; done
[ -s "$work/port" ] || { echo "e2e_library: the test server did not start" >&2; exit 77; }
base="https://127.0.0.1:$(cat "$work/port")"
sum() { "$PY" -I -c "import json; print(json.load(open('$work/sums.json'))['$1'])"; }
mkcite() { # name sha file
  "$PY" -I - "$work/$1" "$2" "$base/$3" <<'EOF'
import json, sys
name, sha, url = sys.argv[1:4]
json.dump({"schema": "ext.library.citation/v1", "library": "ext_lib", "version": "1.0.0", "assets": [{
    "targets": ["linux/amd64", "darwin/arm64"], "url": url, "sha256": sha, "root": "lib-1.0",
    "drivers": {"cgo": {"include": "include", "static": "lib/liblib.a", "cflags": ["-DLIB_STATIC"], "ldflags": ["-lm"]},
                "purego": {"shared": "lib/liblib.so"}, "c2go": {"go": "go"}}}]}, open(name, "w"))
EOF
}
mkcite good.json "$(sum a)" a.tar.gz
mkcite wrongsum.json "$(printf '%064d' 1)" a.tar.gz
mkcite evil.json "$(sum evil)" evil.tar.gz

# --- fetch lays a Go package out
expect "fetch lays out cgo, purego and c2go" 0 "$TOOL" fetch "$work/good.json" "$work/pkg" "$work/cert.pem" cgo,purego,c2go linux/amd64,darwin/arm64 "$work/cache1"
for f in .fetched doc.go include/lib.h include/sub/deep.h lib/linux_amd64/liblib.a lib/darwin_arm64/liblib.so cgo_linux_amd64.go purego_darwin_arm64.go a.go; do
  [ -f "$work/pkg/$f" ] || fail "fetch wrote no $f"
done
grep -q '^#cgo CFLAGS: -I${SRCDIR}/include -DLIB_STATIC$' "$work/pkg/cgo_linux_amd64.go" || fail "cgo file: $(cat "$work/pkg/cgo_linux_amd64.go")"
grep -q '^package lib$' "$work/pkg/a.go" || fail "the c2go file takes the package name"
[ ! -e "$work/pkg/a_test.go" ] || fail "a test file was copied"
cmp -s "$work/pkg/lib/linux_amd64/liblib.so" "$work/pkg/lib/darwin_arm64/liblib.so" && ok "the shared library is laid out per target" || fail "per-target libraries differ"
ls "$work/cache1" | grep -q "^$(sum a).tar.gz$" && ok "the verified archive is cached" || fail "no cached archive"
echo "stale" >"$work/pkg/stale.txt"
expect "fetch from the cache while the origin is gone" 0 "$TOOL" fetch "$work/good.json" "$work/pkg2" "$work/nonexistent.pem" purego linux/amd64 "$work/cache1"
printf 'include/lib.h\nlib/linux_amd64/liblib.a\n' >>"$work/pkg/.fetched"
expect "fetch again replaces what it wrote" 0 "$TOOL" fetch "$work/good.json" "$work/pkg" "$work/cert.pem" purego linux/amd64 "$work/cache1"
[ ! -e "$work/pkg/include" ] && [ ! -e "$work/pkg/a.go" ] && [ -f "$work/pkg/stale.txt" ] && ok "only fetch's own files are removed" || fail "re-fetch cleanup"
expect "a wrong pin is refused" 1 "$TOOL" fetch "$work/wrongsum.json" "$work/pkg3" "$work/cert.pem" cgo linux/amd64 "$work/cache2"
grep -q "has sha256" "$work/err" || fail "pin message: $(cat "$work/err")"
[ ! -e "$work/pkg3" ] && [ -z "$(ls "$work/cache2" 2>/dev/null)" ] && ok "nothing is written on a pin failure" || fail "files after a pin failure"
expect "an archive that leaves its root is refused" 1 "$TOOL" fetch "$work/evil.json" "$work/pkg4" "$work/cert.pem" cgo linux/amd64 "$work/cache3"
expect "an untrusted origin is refused" 1 "$TOOL" fetch "$work/good.json" "$work/pkg5" "$work/key.pem" cgo linux/amd64 "$work/cache4"
expect "a target the citation lacks is refused" 1 "$TOOL" fetch "$work/good.json" "$work/pkg6" "$work/cert.pem" cgo windows/amd64 "$work/cache5"

# --- shared places one library in a cache
expect "shared downloads and places the library" 0 "$TOOL" shared "$work/good.json" "$work/shared" "$work/cert.pem" linux/amd64 "$work/cache6"
path=$(cat "$work/out")
[ -x "$path" ] && [ -f "$path.sha256" ] && cmp -s "$path" "$work/pkg/lib/linux_amd64/liblib.so" && ok "the library and its digest are placed" || fail "shared placement: $path"
case "$path" in */ext_lib/"$(sum a)"/liblib.so) ok "the library is kept under its pin" ;; *) fail "unexpected path $path" ;; esac
kill "$server" 2>/dev/null; wait "$server" 2>/dev/null || true; server=""
expect "a kept library is used without the origin" 0 "$TOOL" shared "$work/good.json" "$work/shared" "$work/cert.pem" linux/amd64 "$work/cache6x"
[ "$(cat "$work/out")" = "$path" ] || fail "kept library path changed"
echo tampered >>"$path"
expect "a tampered library is replaced from the cached archive" 0 "$TOOL" shared "$work/good.json" "$work/shared" "$work/cert.pem" linux/amd64 "$work/cache6"
cmp -s "$path" "$work/pkg/lib/linux_amd64/liblib.so" && ok "the tampered copy was restored" || fail "tampered copy kept"
rm -rf "$work/cache6"
echo tampered >>"$path"
expect "offline with nothing cached is refused" 1 "$TOOL" shared "$work/good.json" "$work/shared" "$work/cert.pem" linux/amd64 "$work/cache6" offline
grep -q "not cached and offline" "$work/err" || fail "offline message: $(cat "$work/err")"

[ -n "$EXT" ] || { [ $fails -eq 0 ] || exit 1; echo "e2e_library passed"; exit 0; }

# --- bundle native jobs and ext bundle fetch|bind through the real binary (archives from the cache)
mkdir -p "$work/gomod" "$work/xhome/cache/native"
cp "$work/www/a.tar.gz" "$work/xhome/cache/native/$(sum a).tar.gz"
printf 'module example.com/m\n\ngo 1.22\n' >"$work/gomod/go.mod"
"$PY" -I - "$work" "$(sum a)" <<'EOF'
import json, sys
work, sha = sys.argv[1:3]
target = "linux/amd64" if sys.platform.startswith("linux") else "darwin/arm64"
import platform
if sys.platform == "darwin": target = "darwin/" + ("arm64" if platform.machine() == "arm64" else "amd64")
def cite(library="ext_lib"):
    return {"schema": "ext.library.citation/v1", "library": library, "version": "1.0.0", "assets": [{
        "targets": [target], "url": "https://example.invalid/" + sha + ".tar.gz", "sha256": sha, "root": "lib-1.0",
        "drivers": {"cgo": {"include": "include", "static": "lib/liblib.a"}, "purego": {"shared": "lib/liblib.so"}, "c2go": {"go": "go"}}}]}
def bundle(name, native, tgt=target):
    json.dump({"apiVersion": "ext.bundle/v1", "target": tgt, "packages": [], "native": native}, open(work + "/" + name, "w"))
job = lambda d, **kw: dict({"citation": cite(), "drivers": ["purego"], "dir": d}, **kw)
bundle("native.json", [job("libs/lib", package="lib")])
bundle("native-two.json", [job("libs/a"), dict(job("libs/b"), citation=cite("ext_other"))])
bundle("native-dup.json", [job("libs/a"), job("libs/b")])
bundle("native-hidden.json", [job(".state/lib")])
bundle("native-keyword.json", [job("libs/lib", package="func")])
bundle("native-overlap.json", [job("libs/a"), dict(job("libs/a/sub"), citation=cite("ext_other"))])
json.dump(cite(), open(work + "/x.citation.json", "w"))
open(work + "/target", "w").write(target)
EOF
run_ext() { (cd "$work/gomod" && EXT_HOME="$work/xhome" "$EXT" "$@"); }
expect "native plan lists the selections" 0 run_ext bundle plan "$work/native.json"
grep -q '"native":\[{"library":"ext_lib","version":"1.0.0","dir":"libs/lib","package":"lib","selections":\[{"target":"' "$work/out" && ok "the plan names the library, directory and package" || fail "native plan: $(cat "$work/out")"
expect "inspect agrees with plan" 0 run_ext bundle inspect "$work/native.json"
expect "a duplicate native library is refused" 1 run_ext bundle plan "$work/native-dup.json"
grep -q "duplicate native library ext_lib" "$work/err" || fail "duplicate message: $(cat "$work/err")"
expect "a hidden destination is refused" 1 run_ext bundle plan "$work/native-hidden.json"
expect "a Go keyword is not a package name" 1 run_ext bundle plan "$work/native-keyword.json"
expect "overlapping destinations are refused" 1 run_ext bundle plan "$work/native-overlap.json"
expect "native install publishes the output" 0 run_ext bundle install "$work/native-two.json"
grep -q '"state":"complete","completed":\["native:ext_lib","native:ext_other"\],"artifactRoot":"' "$work/out" && ok "the journal names both jobs and the artifact root" || fail "install output: $(cat "$work/out")"
target=$(cat "$work/target")
dest="$work/xhome/artifacts/native/$target/libs/a"
[ -f "$dest/purego_$(echo "$target" | tr / _).go" ] && [ -f "$dest/.fetched" ] && ok "the library is laid out under the artifact root" || fail "no output in $dest"
[ -f "$work/xhome/artifacts/native/$target/.ext-bundle-state/"*.json ] 2>/dev/null || ls "$work/xhome/artifacts/native/$target/.ext-bundle-state" | grep -q "json$" && ok "a receipt is kept" || fail "no receipt"
expect "installing again changes nothing" 0 run_ext bundle install "$work/native-two.json"
echo "local edit" >>"$dest/doc.go"
expect "a destination a user changed is not replaced" 1 run_ext bundle install "$work/native-two.json"
grep -q "preserve user changes" "$work/err" || fail "user-change message: $(cat "$work/err")"
grep -q "local edit" "$dest/doc.go" && ok "the user's edit is untouched" || fail "the edit was lost"

# --- ext bundle fetch and bind (they find the module through the go tool)
if command -v go >/dev/null 2>&1; then
  fakehome="$work/fakehome"
  mkdir -p "$fakehome/Library/Caches/ext-go/archives" "$fakehome/.cache/ext-go/archives"
  cp "$work/www/a.tar.gz" "$fakehome/Library/Caches/ext-go/archives/$(sum a).tar.gz"
  cp "$work/www/a.tar.gz" "$fakehome/.cache/ext-go/archives/$(sum a).tar.gz"
  fetch_ext() { (cd "$work/gomod" && HOME="$fakehome" XDG_CACHE_HOME="$fakehome/.cache" "$EXT" "$@"); }
  expect "bundle fetch writes internal/extlib/<lib>" 0 fetch_ext bundle fetch -lib lib -citation "$work/x.citation.json" -driver purego,c2go -target "$target" -offline
  [ -f "$work/gomod/internal/extlib/lib/doc.go" ] && [ -f "$work/gomod/internal/extlib/lib/a.go" ] || fail "bundle fetch wrote no package"
  expect "fetch needs a citation" 1 fetch_ext bundle fetch -lib lib
  grep -q "no citation for lib" "$work/err" || fail "citation message: $(cat "$work/err")"
  expect "fetch refuses a directory outside the module" 1 fetch_ext bundle fetch -lib lib -citation "$work/x.citation.json" -dir ../outside -offline
  grep -q "outside the module" "$work/err" || fail "outside message: $(cat "$work/err")"
  description="$(cd "$(dirname "$0")/../../.." && pwd)/lib/pledge/interface.json"
  if [ -f "$description" ]; then
    expect "bundle bind writes the binding" 0 fetch_ext bundle bind -lib pledge -description "$description"
    grep -q "^package pledgebind$" "$work/gomod/internal/extlib/pledgebind/pledgebind.go" && ok "the binding has its package" || fail "no binding written"
    grep -q "func (x \*Library) BundlePlan(in json.RawMessage)" "$work/gomod/internal/extlib/pledgebind/pledgebind.go" && ok "the binding has the library's operations" || fail "binding lacks BundlePlan"
  fi
  expect "fetch outside a Go module is refused" 1 sh -c "cd '$work' && '$EXT' bundle fetch -lib lib -citation x.citation.json"
  grep -q "run inside a Go module" "$work/err" || fail "module message: $(cat "$work/err")"
fi

[ $fails -eq 0 ] || { echo "$fails e2e_library check(s) failed" >&2; exit 1; }
echo "e2e_library passed"

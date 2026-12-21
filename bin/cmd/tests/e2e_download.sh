#!/bin/sh
# Downloads over real TLS from a local server with a self-signed certificate:
# a small file, redirect handling (https to https, and https to http refused),
# the size cap, a server that is not trusted, and no file left behind on failure.
#
#   tests/e2e_download.sh <download-tool>
set -eu

TOOL=$1
PY=$(command -v python3) || { echo "e2e_download: python3 is required" >&2; exit 77; }
command -v openssl >/dev/null 2>&1 || { echo "e2e_download: openssl is required" >&2; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-download.XXXXXX")
server=""
trap '[ -z "$server" ] || kill "$server" 2>/dev/null; rm -rf "$work"' EXIT INT TERM
fails=0
mkdir -p "$work/www"

openssl req -x509 -newkey rsa:2048 -nodes -keyout "$work/key.pem" -out "$work/cert.pem" -days 2 \
  -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" >/dev/null 2>&1 || exit 77
head -c 4096 /dev/zero | tr '\0' 'x' >"$work/www/small.bin"
head -c 200000 /dev/zero | tr '\0' 'y' >"$work/www/big.bin"

cat >"$work/server.py" <<'EOF'
import http.server, ssl, sys
www, cert, key, portfile = sys.argv[1:5]
class H(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k): super().__init__(*a, directory=www, **k)
    def do_GET(self):
        if self.path == "/hop":
            self.send_response(302); self.send_header("Location", "/small.bin"); self.end_headers(); return
        if self.path == "/downgrade":
            self.send_response(302); self.send_header("Location", "http://127.0.0.1:1/small.bin"); self.end_headers(); return
        if self.path == "/loop":
            self.send_response(302); self.send_header("Location", "/loop"); self.end_headers(); return
        super().do_GET()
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
[ -s "$work/port" ] || { echo "e2e_download: the test server did not start" >&2; exit 77; }
base="https://127.0.0.1:$(cat "$work/port")"

# check <label> <want exit 0|1> <path> [max-bytes] [ca]
check() {
  label=$1 want=$2 path=$3 max=${4:-} ca=${5:-$work/cert.pem}
  rm -f "$work/out.bin"
  set +e
  if [ -n "$max" ]; then "$TOOL" "$base$path" "$work/out.bin" "$ca" "$max" 2>"$work/err"
  else "$TOOL" "$base$path" "$work/out.bin" "$ca" 2>"$work/err"; fi
  code=$?
  set -e
  if [ "$want" = 0 ] && [ "$code" -ne 0 ]; then echo "FAIL $label: exit $code"; sed 's/^/     /' "$work/err"; fails=$((fails + 1)); return; fi
  if [ "$want" != 0 ] && [ "$code" -eq 0 ]; then echo "FAIL $label: succeeded"; fails=$((fails + 1)); return; fi
  if [ "$want" != 0 ] && [ -e "$work/out.bin" ]; then echo "FAIL $label: a file was left behind"; fails=$((fails + 1)); return; fi
  echo "ok   $label"
}

check "download a file" 0 /small.bin
cmp -s "$work/out.bin" "$work/www/small.bin" || { echo "FAIL downloaded bytes differ"; fails=$((fails + 1)); }
check "follow an https redirect" 0 /hop
check "refuse a redirect to http" 1 /downgrade
check "stop a redirect loop" 1 /loop
check "enforce the size cap" 1 /big.bin 1000
check "a missing file fails" 1 /nope.bin
# Trusting a different certificate must reject the server.
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$work/k2.pem" -out "$work/other.pem" -days 2 -subj "/CN=other" >/dev/null 2>&1
check "an untrusted server is refused" 1 /small.bin "" "$work/other.pem"

[ $fails -eq 0 ] || { echo "$fails e2e_download check(s) failed" >&2; exit 1; }
echo "e2e_download passed"

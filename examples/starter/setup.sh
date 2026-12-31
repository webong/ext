#!/bin/sh
# Puts what the example needs into .ext/ beside this file: ext's engine and its Python package, and
# into addon/node_modules its JavaScript package. Everything comes from ext's releases on GitHub and
# is held to their checksums. It changes nothing else; to undo it, delete those two directories.
set -eu
cd "$(dirname "$0")"

ENGINE=0.11.0
PYTHON=0.4.0
TS=0.2.0

for tool in python3 node npm curl tar; do
  command -v "$tool" >/dev/null || { echo "setup.sh needs $tool" >&2; exit 1; }
done
[ "$(node -p 'process.versions.node.split(".")[0]')" -ge 22 ] || { echo 'setup.sh needs Node.js 22 or later' >&2; exit 1; }

case "$(uname -s)-$(uname -m)" in
  Darwin-*) target=macos-universal suffix=dylib ;;
  Linux-x86_64) target=linux-x86_64 suffix=so ;;
  Linux-aarch64 | Linux-arm64) target=linux-aarch64 suffix=so ;;
  *) echo "setup.sh knows macOS and Linux only, not $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac

mkdir -p .ext/download

# fetch <release> <file>: downloads one file of a release and checks it.
fetch() {
  if [ -n "${EXT_STARTER_PACKAGES:-}" ]; then # ext's own tests: files built from a checkout
    cp "$EXT_STARTER_PACKAGES/$2" ".ext/download/$2"
    return
  fi
  url="https://github.com/webong/ext/releases/download/$1"
  echo "fetching $2"
  curl -fsSL --retry 3 -o ".ext/download/$2" "$url/$2"
  curl -fsSL --retry 3 -o ".ext/download/$1.checksums.txt" "$url/checksums.txt"
  want="$(awk -v f="$2" '{ name = $2; sub("^[*]?([.]/)?", "", name); if (name == f) print $1 }' ".ext/download/$1.checksums.txt")"
  got="$(python3 -c 'import hashlib, sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' ".ext/download/$2")"
  [ -n "$want" ] && [ "$want" = "$got" ] || { echo "$2 does not match the release's checksum" >&2; exit 1; }
}

engine="ext-pledge-$ENGINE-$target"
wheel="ext_io-$PYTHON-py3-none-any.whl"
fetch "ext-pledge-v$ENGINE" "$engine.tar.gz"
fetch "ext-python-v$PYTHON" "$wheel"
fetch "ext-ts-v$TS" "ext-io-$TS.tgz"

tar -xzf ".ext/download/$engine.tar.gz" -C .ext/download
cp -L ".ext/download/$engine/lib/libext_pledge_host.$suffix" .ext/libext_pledge_host

python3 -m venv .ext/venv
.ext/venv/bin/python -m pip install --quiet --disable-pip-version-check --no-index --force-reinstall ".ext/download/$wheel"

cp ".ext/download/ext-io-$TS.tgz" .ext/ext-io.tgz
npm install --prefix addon --silent --no-package-lock --no-audit --no-fund

echo 'ready: .ext/venv/bin/python host.py ping localhost'

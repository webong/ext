#!/bin/sh
# End to end for "ext package pack | build | seal | test | doctor": a directory is sealed for a
# target into a new zip or in place, the zip installs and verifies through the engine, a build runs its
# command in a copy of the source and packs what it produced, one executable is sealed into a
# directory, and the refusals (existing output, symlinked or mismatched artifacts, bad flags,
# a failing build command) leave nothing behind.
#
#   tests/e2e_author.sh <ext-binary>
set -eu

EXT=$1
work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-author.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
fails=0
export EXT_HOME="$work/home"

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

src="$work/src"
mkdir -p "$src/bin" "$src/tree/sub"
printf '#!/bin/sh\nexit 0\n' >"$src/bin/run"
chmod 755 "$src/bin/run"
echo a >"$src/tree/a.txt"
echo b >"$src/tree/sub/b.txt"
echo other >"$src/bin/other.exe"
cat >"$src/ext.json" <<'JSON'
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"example/author","version":"1.0.0"},
 "contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run"}]}],
 "artifacts":[{"name":"main","path":"bin/run"},{"name":"data","path":"tree","kind":"tree"},
              {"name":"other","path":"bin/other.exe","os":"windows","arch":"amd64"}],
 "entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.command/v1"]},
                {"name":"other","runtime":"argv","artifact":"other","protocols":["ext.command/v1"]}]}
JSON

expect "test checks a directory" 0 "manifest and declared artifacts valid" "" -- package test "$src" --os linux --arch amd64
expect "pack needs --output" 2 "" "ext: --output is required" -- package pack "$src"
expect "pack needs a directory" 2 "" "requires a directory or package ID" -- package pack
expect "pack refuses extra arguments" 2 "" "unexpected package arguments" -- package pack "$src" extra --output "$work/x.zip"
expect "pack refuses unknown flags" 2 "" "flag provided but not defined: -bogus" -- package pack "$src" --bogus
expect "pack refuses a bad target" 1 "" "invalid package target" -- package pack "$src" --output "$work/bad.zip" --os BAD
expect "pack seals a zip" 0 "packed package $work/out.zip" "" -- package pack "$src" --output "$work/out.zip" --os linux --arch amd64
expect "pack never overwrites" 1 "" "output already exists" -- package pack "$src" --output "$work/out.zip" --os linux --arch amd64
expect "pack creates parents" 0 "packed package" "" -- package pack "$src" --output "$work/deep/er/out.zip" --os linux --arch amd64

# The sealed manifest pins every kept artifact and drops the other target's.
mkdir "$work/unz"
if command -v unzip >/dev/null 2>&1; then
  unzip -q "$work/out.zip" -d "$work/unz"
  grep -q '"sha256"' "$work/unz/ext.json" || { echo "FAIL manifest lacks digests"; fails=$((fails + 1)); }
  grep -q 'other.exe' "$work/unz/ext.json" && { echo "FAIL other target's artifact kept"; fails=$((fails + 1)); }
  [ -f "$work/unz/tree/sub/b.txt" ] || { echo "FAIL tree artifact missing"; fails=$((fails + 1)); }
  [ ! -e "$work/unz/bin/other.exe" ] || { echo "FAIL other target's file copied"; fails=$((fails + 1)); }
  grep -q '"revision": "[0-9a-f]\{64\}"' "$work/unz/ext.json" || { echo "FAIL revision not a digest"; fails=$((fails + 1)); }
  echo "ok   sealed contents"
fi

if command -v sha256sum >/dev/null 2>&1; then zsha=$(sha256sum "$work/out.zip" | cut -d' ' -f1)
else zsha=$(shasum -a 256 "$work/out.zip" | cut -d' ' -f1); fi
expect "the zip installs and verifies" 0 "installed example/author" "" -- package install "$work/out.zip" --sha256 "$zsha"
expect "doctor reports an untrusted package" 1 "trusted=false" "" -- package doctor example/author
expect "trust" 0 "trusted example/author" "" -- package trust example/author
# The package is sealed for linux/amd64, so doctor passes only on such a host.
want=1
[ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ] && want=0
expect "doctor a trusted package" "$want" "integrity=valid trusted=true target-compatible=" "" -- package doctor example/author
expect "doctor unknown id" 1 "" "not installed" -- package doctor example/missing

# Refusals.
rm -rf "$work/sl" && cp -R "$src" "$work/sl" && rm "$work/sl/bin/run" && ln -s /etc/hosts "$work/sl/bin/run"
expect "pack refuses a symlinked artifact" 1 "" "symlink is not a package artifact: bin/run" -- package pack "$work/sl" --output "$work/sl.zip" --os linux --arch amd64
rm -rf "$work/mm" && cp -R "$src" "$work/mm"
python3 - "$work/mm/ext.json" <<'PY' 2>/dev/null || true
import json, sys
p = sys.argv[1]; m = json.load(open(p)); m["artifacts"][0]["sha256"] = "1" * 64; json.dump(m, open(p, "w"))
PY
if command -v python3 >/dev/null 2>&1; then
  expect "pack refuses a digest mismatch" 1 "" "does not match the digest the manifest gives" -- package pack "$work/mm" --output "$work/mm.zip" --os linux --arch amd64
fi
[ ! -e "$work/sl.zip" ] || { echo "FAIL a refused pack left output"; fails=$((fails + 1)); }

# build: the command runs in a copy, with the target in its environment.
b="$work/b"
mkdir -p "$b"
cat >"$b/ext.json" <<'JSON'
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"example/built","version":"1.0.0"},
 "contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run"}]}],
 "artifacts":[{"name":"main","path":"out/run"}],
 "entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.command/v1"]}]}
JSON
expect "build needs a command" 1 "" "requires an explicit command" -- package build "$b" --output "$work/b0.zip"
expect "build runs its command" 0 "built package $work/b1.zip" "" -- package build "$b" --output "$work/b1.zip" --os linux --arch amd64 -- \
  /bin/sh -c 'mkdir -p out && printf "%s %s\n" "$EXT_PACKAGE_OS" "$GOARCH" > out/run && chmod 755 out/run'
[ ! -e "$b/out" ] || { echo "FAIL build touched the source directory"; fails=$((fails + 1)); }
if command -v unzip >/dev/null 2>&1; then
  [ "$(unzip -p "$work/b1.zip" out/run)" = "linux amd64" ] || { echo "FAIL build environment"; fails=$((fails + 1)); }
fi
expect "build reports a failing command" 1 "" "exit status 3" -- package build "$b" --output "$work/b2.zip" -- /bin/sh -c 'echo oops; exit 3'
expect "build shows the command's output" 1 "" "oops" -- package build "$b" --output "$work/b2.zip" -- /bin/sh -c 'echo oops; exit 3'
expect "build reports a missing command" 1 "" "executable file not found" -- package build "$b" --output "$work/b3.zip" -- no-such-command-here
expect "build needs the declared output" 1 "" "no such file or directory" -- package build "$b" --output "$work/b4.zip" -- /bin/sh -c true
[ ! -e "$work/b2.zip" ] && [ ! -e "$work/b4.zip" ] || { echo "FAIL a failed build left output"; fails=$((fails + 1)); }

# pack --descriptor seals one executable into a directory.
cat >"$work/desc.json" <<'JSON'
{"apiVersion":"ext.io.pc/v1","identity":{"id":"example/sealed","version":"1.0.0"},
 "contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run"}]}]}
JSON
printf '#!/bin/sh\nexit 0\n' >"$work/prog"
chmod 755 "$work/prog"
expect "seal needs every flag" 2 "" "requires --descriptor, --protocol, --binary and --output" -- package pack --descriptor "$work/desc.json"
expect "seal an executable" 0 "packed example/sealed in $work/sealed" "" -- package pack --descriptor "$work/desc.json" --protocol ext.command/v1 --binary "$work/prog" --output "$work/sealed"
[ -x "$work/sealed/provider" ] && [ -f "$work/sealed/ext.json" ] || { echo "FAIL sealed layout"; fails=$((fails + 1)); }
expect "seal never reuses a directory" 1 "" "output directory exists" -- package pack --descriptor "$work/desc.json" --protocol ext.command/v1 --binary "$work/prog" --output "$work/sealed"
expect "seal needs a declared protocol" 1 "" "invalid plugin contract" -- package pack --descriptor "$work/desc.json" --protocol other/v1 --binary "$work/prog" --output "$work/sealed2"
expect "the sealed directory installs" 0 "installed example/sealed" "" -- package install "$work/sealed"

# index: a registry index over one package sealed for two targets.
mkdir "$work/idx"
"$EXT" package pack "$src" --output "$work/idx/a-linux.zip" --os linux --arch amd64 >/dev/null
"$EXT" package pack "$src" --output "$work/idx/a-darwin.zip" --os darwin --arch arm64 >/dev/null
expect "index usage" 2 "" "usage: ext package index" -- package index "$work/idx/index.json"
expect "index two targets" 0 "wrote package index" "" -- package index "$work/idx/index.json" "$work/idx/a-linux.zip" "$work/idx/a-darwin.zip"
grep -q '"linux/amd64"' "$work/idx/index.json" && grep -q '"darwin/arm64"' "$work/idx/index.json" || { echo "FAIL index targets"; fails=$((fails + 1)); }
expect "index repeats a platform" 1 "" "repeats platform" -- package index "$work/idx/again.json" "$work/idx/a-linux.zip" "$work/idx/a-linux.zip"
mkdir "$work/idx2"
cp "$work/idx/a-linux.zip" "$work/idx2/a.zip"
expect "index needs archives beside it" 1 "" "URL-safe filename beside the index" -- package index "$work/idx/elsewhere.json" "$work/idx2/a.zip"

# seal <dir> seals a template in place. One artifact name serves every target, with its own path on
# each, and --version records the identity's version.
built="$work/built"
mkdir -p "$built"
echo unix >"$built/tool"
echo windows >"$built/tool.exe"
echo kept >"$built/notes.txt"
cat >"$built/ext.json" <<'JSON'
{"apiVersion":"ext.io/v1","kind":"package",
 "identity":{"id":"example/built","revision":"r1","version":"dev"},
 "contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run"}]}],
 "artifacts":[{"name":"exe","path":"tool","os":"darwin"},{"name":"exe","path":"tool","os":"linux"},
              {"name":"exe","path":"tool.exe","os":"windows"}],
 "entrypoints":[{"name":"main","runtime":"process","artifact":"exe","protocols":["ext.io.pc/v1"]}]}
JSON
cp "$built/ext.json" "$work/built.template.json"
expect "test a per-target template" 0 "valid for windows/arm64" "" -- package test "$built" --os windows --arch arm64
expect "a target the template does not run on" 1 "" "declares nothing that runs on freebsd/amd64" -- package test "$built" --os freebsd --arch amd64
expect "seal writes no zip" 2 "" "flag provided but not defined: -output" -- package seal "$built" --output "$work/no.zip"
expect "seal needs a directory" 2 "" "requires a directory or package ID" -- package seal
expect "seal in place" 0 "sealed package example/built 2.0.0 for windows/amd64" "" -- package seal "$built" --os windows --arch amd64 --version 2.0.0
grep -q '"path": "tool.exe"' "$built/ext.json" && ! grep -q '"path": "tool",' "$built/ext.json" && grep -q '"version": "2.0.0"' "$built/ext.json" \
  || { echo "FAIL sealed the wrong target's artifact or version"; sed 's/^/     /' "$built/ext.json"; fails=$((fails + 1)); }
[ -f "$built/notes.txt" ] && [ -f "$built/tool" ] || { echo "FAIL seal moved a file"; fails=$((fails + 1)); }
expect "a sealed manifest seals again" 0 "sealed package" "" -- package seal "$built" --os windows --arch amd64
# A directory that holds only what its manifest declares installs once sealed.
alone="$work/alone"
mkdir -p "$alone"
echo unix >"$alone/tool"
cp "$work/built.template.json" "$alone/ext.json"
expect "seal for linux" 0 "for linux/arm64" "" -- package seal "$alone" --os linux --arch arm64
expect "a sealed directory installs" 0 "installed example/built dev" "" -- package install "$alone"

[ $fails -eq 0 ] || { echo "$fails e2e_author check(s) failed" >&2; exit 1; }
echo "e2e_author passed"

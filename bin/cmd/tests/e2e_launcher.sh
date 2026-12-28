#!/bin/sh
# End to end for launchers: a package that declares "ext.launcher/v1" gets its files copied
# beside ext when the user trusts it, and they go away on untrust and remove. A file ext did
# not install is never replaced, and a conflict leaves nothing half installed.
#
#   tests/e2e_launcher.sh <ext-binary>
set -eu

EXT=$1
work=$(mktemp -d "${TMPDIR:-/tmp}/ext-e2e-launcher.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
fails=0
export EXT_HOME="$work/home"
export EXT_BIN_DIR="$work/bin"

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
check() { # check <label> <test args>
  label=$1
  shift
  if "$@"; then echo "ok   $label"; else echo "FAIL $label"; fails=$((fails + 1)); fi
}

sha() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }

# make_package <dir> <id> <launchers json>
make_package() {
  mkdir -p "$1/files"
  printf '#!/bin/sh\nexit 0\n' >"$1/main"
  chmod 755 "$1/main"
  printf '#!/bin/sh\necho %s\n' "$2" >"$1/files/tool-$(echo "$2" | tr / -)"
  chmod 755 "$1/files/tool-$(echo "$2" | tr / -)"
  cat >"$1/ext.json" <<JSON
{"apiVersion":"ext.io/v1","kind":"package",
 "metadata":{"ext.launcher/v1":{"launchers":$3}},
 "identity":{"id":"$2","version":"1.0.0"},
 "contracts":[{"name":"example.tool","version":"v1","operations":[{"name":"run"}]}],
 "artifacts":[{"name":"main","path":"main"},
              {"name":"first","path":"files/tool-$(echo "$2" | tr / -)"}],
 "entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["example.tool/v1"]}]}
JSON
}

install_package() { # install_package <dir> <zip>
  "$EXT" package pack "$1" --output "$2" >/dev/null
  "$EXT" package install "$2" --sha256 "$(sha "$2")" >/dev/null
}

a="$work/a"
make_package "$a" example/a '[{"name":"alpha","artifact":"first"}]'
install_package "$a" "$work/a.zip"
check "installing places no launcher" test ! -e "$work/bin/alpha"
expect "trust installs the launcher" 0 "launchers installed in $work/bin: alpha" "" -- package trust example/a
check "the launcher is the package's file" cmp -s "$work/bin/alpha" "$a/files/tool-example-a"
check "the launcher is executable" test -x "$work/bin/alpha"
check "alpha runs" test "$("$work/bin/alpha")" = example/a
expect "trust again keeps it" 0 "trusted example/a" "" -- package trust example/a
expect "untrust removes it" 0 "no longer trusted" "" -- package untrust example/a
check "the launcher is gone" test ! -e "$work/bin/alpha"
expect "trust restores it" 0 "alpha" "" -- package trust example/a
expect "remove removes it" 0 "removed example/a" "" -- package remove example/a --force
check "removed with the package" test ! -e "$work/bin/alpha"

# A file ext did not install is never replaced, and nothing is half installed.
printf 'mine\n' >"$work/bin/beta"
b="$work/b"
make_package "$b" example/b '[{"name":"alpha","artifact":"first"},{"name":"beta","artifact":"first"}]'
install_package "$b" "$work/b.zip"
expect "a foreign file blocks trust" 1 "" "exists and is not a launcher installed by example/b" -- package trust example/b
check "the foreign file is untouched" test "$(cat "$work/bin/beta")" = mine
check "no launcher was half installed" test ! -e "$work/bin/alpha"
rm "$work/bin/beta"
expect "trust after the conflict is cleared" 0 "alpha beta" "" -- package trust example/b

# Another package cannot take a name a trusted package holds.
c="$work/c"
make_package "$c" example/c '[{"name":"alpha","artifact":"first"}]'
install_package "$c" "$work/c.zip"
expect "a launcher held by another package" 1 "" "exists and is not a launcher installed by example/c" -- package trust example/c
check "the holder keeps it" test "$("$work/bin/alpha")" = example/b
"$EXT" package untrust example/b >/dev/null
check "untrust leaves the other package's file out" test ! -e "$work/bin/alpha"

# Invalid declarations are refused at trust, before anything is approved.
d="$work/d"
make_package "$d" example/d '[{"name":"Bad Name","artifact":"first"}]'
install_package "$d" "$work/d.zip"
expect "an invalid name" 1 "" "invalid launcher name" -- package trust example/d
e="$work/e"
make_package "$e" example/e '[{"name":"gamma","artifact":"missing"}]'
install_package "$e" "$work/e.zip"
expect "an unknown artifact" 1 "" "names no file artifact" -- package trust example/e
check "an invalid package is not trusted" sh -c "\"$EXT\" package list | grep example/e | grep -q untrusted"

# A program-only package: no entrypoint and no contract, its program its launcher (a product's
# package is one). The program may be larger than a script.
f="$work/f"
mkdir -p "$f"
{ printf '#!/bin/sh\necho program\nexit 0\n'; head -c 3000000 /dev/zero | tr '\0' '#'; } >"$f/program"
chmod 755 "$f/program"
cat >"$f/ext.json" <<JSON
{"apiVersion":"ext.io/v1","kind":"package",
 "metadata":{"ext.launcher/v1":{"launchers":[{"name":"program","artifact":"executable"}]}},
 "identity":{"id":"example/program","version":"1.0.0"},
 "artifacts":[{"name":"executable","path":"program"}]}
JSON
install_package "$f" "$work/f.zip"
expect "a program-only package trusts" 0 "launchers installed in $work/bin: program" "" -- package trust example/program
check "its program is the launcher" cmp -s "$work/bin/program" "$f/program"
check "the program runs" test "$("$work/bin/program")" = program
expect "a program-only package removes" 0 "removed example/program" "" -- package remove example/program --force
check "its launcher goes with it" test ! -e "$work/bin/program"

[ $fails -eq 0 ] || { echo "$fails e2e_launcher check(s) failed" >&2; exit 1; }
echo "e2e_launcher passed"

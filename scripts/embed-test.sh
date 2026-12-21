#!/usr/bin/env bash
# Link the static ledger, Agenda and pledge into a shared library (tests/embed), check that it
# exports none of their API, and run it beside Ext's own shared libraries in one process.
# Usage: scripts/embed-test.sh [build directory]
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd -P)"
build="${1:-$root/build/embed}"
cmake -S "$root/tests/embed" -B "$build" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$build" --target ext_embed_test -j 4 >/dev/null

case "$(uname -s)" in
  Darwin) consumer="$build/libext_embed_consumer.dylib"; exported=(nm -gU "$consumer") ;;
  *) consumer="$build/libext_embed_consumer.so"; exported=(nm -D --defined-only "$consumer") ;;
esac
symbols="$("${exported[@]}" | awk '{print $NF}' | sed 's/^_//')"
leaked="$(grep -E '^(ext_|yyjson|ext_hash)' <<<"$symbols" | grep -vx ext_embed_check || true)"
if [[ -n "$leaked" ]]; then
  echo "embed: the consumer exports Ext's symbols:" >&2
  sed 's/^/  /' <<<"$leaked" >&2
  exit 1
fi
grep -qx ext_embed_check <<<"$symbols" || { echo 'embed: the consumer does not export ext_embed_check' >&2; exit 1; }
echo 'embed: the consumer exports ext_embed_check and nothing of Ext'
"$build/ext_embed_test"

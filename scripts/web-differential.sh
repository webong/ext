#!/usr/bin/env bash
# Check the Swift and Java modules of src/ctx/web against its Go module beyond the fixtures:
# src/ctx/web/internal/portcorpus records what Go answers for a few thousand URLs, cookie domains,
# userscript names and bookmarklet strings, and each module must answer the same. Run it when
# Go, a module or the corpus changes. GODEBUG=urlstrictcolons=1 is what the ports follow for
# hosts with several colons.
# Usage: scripts/web-differential.sh [android|ios ...]   (default: both; ios needs macOS)
set -euo pipefail
cd "$(dirname "$0")/.."
work="$(mktemp -d "${TMPDIR:-/tmp}/ext-web-diff.XXXXXX")"
trap 'rm -rf "$work"' EXIT
( cd src/ctx/web && GODEBUG=urlstrictcolons=1 go run ./internal/portcorpus "$work/corpus.json" )
export EXT_WEB_DIFF="$work/corpus.json"
platforms=" ${*:-android ios} "
for platform in $platforms; do
  case "$platform" in android|ios) ;; *) echo "unknown platform: $platform (android or ios)" >&2; exit 2 ;; esac
done
if [[ "$platforms" == *" android "* ]]; then scripts/web-android.sh "$work/java"; fi
if [[ "$platforms" == *" ios "* ]]; then
  if [[ "$(uname -s)" == Darwin ]]; then
    scripts/web-ios.sh "$work/swift"
  elif [[ $# -gt 0 ]]; then
    echo 'the Swift module needs macOS' >&2; exit 1
  else
    echo 'skipping the Swift module: it needs macOS'
  fi
fi

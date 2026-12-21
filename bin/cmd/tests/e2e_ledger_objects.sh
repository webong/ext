#!/bin/sh
# Real addon conformance is opt-in; ext CI never fetches adapter repositories.
set -eu
[ -n "${EXT_ADAPTERS:-}" ] || exit 77
[ -f "$EXT_ADAPTERS/sqlite/ext.json" ] || exit 77
EXT=$1
TOOL=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/ext-sqlite-addon.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
export EXT_HOME="$work/home"
"$EXT" package pack "$EXT_ADAPTERS/sqlite" --output "$work/sqlite.zip" >/dev/null
mkdir "$work/sealed"
unzip -q "$work/sqlite.zip" -d "$work/sealed"
"$EXT" package install "$work/sealed" >/dev/null
"$EXT" package trust sqlite >/dev/null
"$TOOL" "$work/graph.db"

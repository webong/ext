#!/usr/bin/env bash
# Builds the pinned wlroots as a static library with only what a headless compositor needs: the
# headless backend, the pixman renderer and the XWayland helper. No GPU, session or input device
# code is compiled in (docs/adr-agent-desktop.md, decision 8).
#
#   build.sh <prefix>     install into <prefix>; does nothing when this version is already there
#
# EXT_WLROOTS_ARCHIVE names an archive already on disk. It is held to the same SHA-256.
set -euo pipefail
version=0.20.3
sha256=461111b1642392c274d09b661147ed53e71e557c096ff63c9ff1ee1831b9fb62
url="https://gitlab.freedesktop.org/wlroots/wlroots/-/releases/$version/downloads/wlroots-$version.tar.gz"

[[ $# == 1 ]] || { echo 'usage: build.sh <prefix>' >&2; exit 2; }
mkdir -p "$1"
prefix=$(cd "$1" && pwd)
stamp="$prefix/.ext-wlroots"
[[ "$(cat "$stamp" 2>/dev/null)" != "$sha256" ]] || exit 0

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
archive="${EXT_WLROOTS_ARCHIVE:-}"
if [[ -z "$archive" ]]; then
  archive="$work/wlroots.tar.gz"
  curl --fail --silent --show-error --location --retry 3 -o "$archive" "$url"
fi
echo "$sha256  $archive" | sha256sum --check --quiet
tar -xzf "$archive" -C "$work"
meson setup "$work/build" "$work/wlroots-$version" --prefix "$prefix" --libdir lib \
  --buildtype release --default-library static --wrap-mode nofallback \
  -Dexamples=false -Dbackends= -Drenderers= -Dallocators= -Dsession=disabled \
  -Dcolor-management=disabled -Dlibliftoff=disabled -Dxcb-errors=disabled -Dxwayland=enabled
meson install -C "$work/build" --quiet
echo "$sha256" >"$stamp"

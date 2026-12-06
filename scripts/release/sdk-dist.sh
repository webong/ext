#!/usr/bin/env bash
# The dist/ branch of a language SDK (ext-python, ext-rust, ext-ts, ext-ruby, ext-php, ext-lua), shared by
# their build.sh and distribute.sh. Each SDK's branch holds, at its root, the package as it ships: the
# unpacked sdist, crate or npm tarball, or for Ruby, PHP and Lua the package directory made to stand
# alone. The build stages it as <name>-X.Y.Z-package.tar.gz beside the release's other assets;
# distribute puts it on dist/<name>, tagged <name>-X.Y.Z (scripts/dist-branch.sh), and checks that the
# tag's archive on GitHub holds the same tree. See "Distribution branches" in docs/module-versioning.md.
. "$(dirname "${BASH_SOURCE[0]}")/../ci/jobs/lib.sh"

# sdk_stage_package <name> <dir>: pack <dir>'s contents as the package archive of <name> at $VERSION.
sdk_stage_package() {
  local name="$1" dir="$2" out
  out="$GITHUB_WORKSPACE/dist/$name-$VERSION"
  mkdir -p "$out"
  [[ -f "$dir/LICENSE" ]] || { echo "$dir: the package tree has no LICENSE" >&2; return 1; }
  tar -czf "$out/$name-$VERSION-package.tar.gz" -C "$dir" .
  echo "staged $name-$VERSION-package.tar.gz"
}

# sdk_distribute <name>: push the staged package to dist/<name> and check the tag's archive.
sdk_distribute() {
  local name="$1" tag archive url work attempt
  tag="$name-$VERSION"
  archive="dist/$name-$VERSION-package.tar.gz"
  scripts/dist-branch.sh "dist/$name" "$tag" "$archive" "$name $VERSION" \
    "Staged by $GITHUB_SERVER_URL/$GITHUB_REPOSITORY/actions/runs/$GITHUB_RUN_ID from $GITHUB_REF_NAME."
  url="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/archive/refs/tags/$tag.tar.gz"
  work="$(mktemp -d)"
  mkdir "$work/staged" "$work/fetched"
  tar -xzf "$archive" -C "$work/staged"
  # Git keeps no empty directory.
  find "$work/staged" -mindepth 1 -type d -empty -delete
  for attempt in 1 2 3 4 5; do
    if curl -fsSL "$url" -o "$work/fetched.tar.gz"; then break; fi
    rm -f "$work/fetched.tar.gz"
    sleep 10
  done
  [[ -f "$work/fetched.tar.gz" ]] || { echo "cannot fetch $url" >&2; return 1; }
  # GitHub's archive puts the tree under one top directory.
  tar -xzf "$work/fetched.tar.gz" -C "$work/fetched" --strip-components=1
  diff -r "$work/staged" "$work/fetched" || { echo "$url does not hold the staged package" >&2; return 1; }
  {
    echo "### $name $VERSION"
    echo
    echo "Branch \`dist/$name\`, tag \`$tag\`: $url"
  } >>"${GITHUB_STEP_SUMMARY:-/dev/null}"
}

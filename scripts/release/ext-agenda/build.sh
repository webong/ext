#!/usr/bin/env bash
# Build the platform archives for tagged releases and release dry runs.
. "$(dirname "$0")/../../ci/jobs/lib.sh"

if [[ "${GITHUB_REF_TYPE:-}" == tag ]]; then
  version="${GITHUB_REF_NAME#ext-agenda-v}"
else
  version="${INPUT_VERSION_DISPATCH:-$(sed -n 's/^project(ext_agenda VERSION \([0-9.]*\) .*/\1/p' lib/agenda/CMakeLists.txt)}"
fi
platform="${MATRIX_PLATFORM:?release platform is required}"
scripts/ext-agenda-release.sh "$version" "$platform" "$RUNNER_TEMP/agenda"
echo "VERSION=$version" >>"$GITHUB_ENV"
mkdir -p release-out
cp "dist/ext-agenda-$version-$platform.tar.gz" "dist/ext-agenda-$version-$platform.sha256" release-out/

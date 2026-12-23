#!/usr/bin/env bash
# The build stage of a CI run (.github/workflows/ci.yml, job build): builds lib/pledge and
# lib/ledger once for one runner, for every runtime/* or base/* cell of that runner that asks for it ("lib" in
# .github/ci/areas.json), and packs both into one archive the cells download.
#
#   scripts/ci/build-lib.sh OUT ARCHIVE
#
# OUT/pledge is lib/pledge's Release build with its shared library (EXT_BUILD_SHARED=ON), all
# targets: the static and shared host libraries, so one build serves both linkages, and the test
# programs the suites run as guests. OUT/ledger is lib/ledger's Release build with its shared
# library and tests. These are the flags scripts/pledge-cengine.sh and
# scripts/package-acceptance.sh build with. A cell finds them through EXT_PLEDGE_BUILD_DIR and
# EXT_LEDGER_BUILD_DIR (scripts/ci/jobs/lib.sh), and has to unpack them at the same OUT, since
# the builds hold their own absolute paths.
set -euo pipefail
cd "$(dirname "$0")/../.."
out="$1" archive="$2"
mkdir -p "$out"
export CC="${CC:-clang}"
cmake -S lib/pledge -B "$out/pledge" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
cmake --build "$out/pledge" -j 4
cmake -S lib/ledger -B "$out/ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=ON
cmake --build "$out/ledger" --config Release -j 4
# An artifact keeps no file modes, so the builds travel as a tar archive. Object files stay
# behind: the libraries already hold them, and no cell builds in these trees.
tar -czf "$archive" --exclude='*.o' -C "$(dirname "$out")" "$(basename "$out")"
ls -l "$archive"

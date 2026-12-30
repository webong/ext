#!/usr/bin/env bash
# engine/surface/posix: build lib/surface and run its tests, also under the sanitizers.
. "$(dirname "$0")/../../lib.sh"

(
scripts/surface-test.sh "$RUNNER_TEMP/surface"
for sanitizer in address,undefined thread; do
  EXT_SURFACE_SANITIZE=$sanitizer scripts/surface-test.sh "$RUNNER_TEMP/surface-${sanitizer%%,*}"
done
)
ci_import_env

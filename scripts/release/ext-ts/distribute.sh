#!/usr/bin/env bash
# ext-ts release, distribute: push the package to dist/ext-ts, tagged ext-ts-X.Y.Z, and check that
# the tag's archive holds it (scripts/release/sdk-dist.sh).
. "$(dirname "$0")/../sdk-dist.sh"

# Push the package
(
set -euo pipefail
sdk_distribute ext-ts
)
ci_import_env

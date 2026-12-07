#!/usr/bin/env bash
# ext-php release, distribute: push the package to dist/ext-php, tagged ext-php-X.Y.Z, and check that
# the tag's archive holds it (scripts/release/sdk-dist.sh).
. "$(dirname "$0")/../sdk-dist.sh"

# Push the package
(
set -euo pipefail
sdk_distribute ext-php
)
ci_import_env

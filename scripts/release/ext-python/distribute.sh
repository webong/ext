#!/usr/bin/env bash
# ext-python release, distribute: push the package to dist/ext-python, tagged ext-python-X.Y.Z, and check that
# the tag's archive holds it (scripts/release/sdk-dist.sh).
. "$(dirname "$0")/../sdk-dist.sh"

# Push the package
(
set -euo pipefail
sdk_distribute ext-python
)
ci_import_env

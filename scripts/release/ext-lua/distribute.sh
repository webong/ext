#!/usr/bin/env bash
# ext-lua release, distribute: push the package to dist/ext-lua, tagged ext-lua-X.Y.Z, and check that
# the tag's archive holds it (scripts/release/sdk-dist.sh).
. "$(dirname "$0")/../sdk-dist.sh"

# Push the package
(
set -euo pipefail
sdk_distribute ext-lua
)
ci_import_env

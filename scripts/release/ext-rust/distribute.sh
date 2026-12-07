#!/usr/bin/env bash
# ext-rust release, distribute: push the package to dist/ext-rust, tagged ext-rust-X.Y.Z, and check that
# the tag's archive holds it (scripts/release/sdk-dist.sh).
. "$(dirname "$0")/../sdk-dist.sh"

# Push the package
(
set -euo pipefail
sdk_distribute ext-rust
)
ci_import_env

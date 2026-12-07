#!/usr/bin/env bash
# ext-ruby release, distribute: push the package to dist/ext-ruby, tagged ext-ruby-X.Y.Z, and check that
# the tag's archive holds it (scripts/release/sdk-dist.sh).
. "$(dirname "$0")/../sdk-dist.sh"

# Push the package
(
set -euo pipefail
sdk_distribute ext-ruby
)
ci_import_env

#!/usr/bin/env bash
# Publish the assembled and attested release.
. "$(dirname "$0")/../../ci/jobs/lib.sh"

gh release create "$GITHUB_REF_NAME" dist/* --verify-tag --generate-notes --latest=false --title "$GITHUB_REF_NAME"

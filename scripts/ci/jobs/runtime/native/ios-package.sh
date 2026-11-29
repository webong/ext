#!/usr/bin/env bash
# runtime/native/ios-package: drafted from .github/workflows/native.yml (job ios-package).
. "$(dirname "$0")/../../lib.sh"

# (action actions/checkout@v5)

# Check Apple packaging toolchain
(
xcodebuild -version
xcrun --sdk iphoneos --show-sdk-path
cmake --version
)
ci_import_env

# Stage the ext-ios and ext-macos releases (non-publishing)
(
scripts/ext-darwin-release.sh --platform ios 0.0.0
scripts/ext-darwin-release.sh --platform macos 0.0.0
)
ci_import_env

# The Swift web module against Go's answers (src/ctx/web/internal/portcorpus)
(
scripts/web-differential.sh ios
)
ci_import_env

# Native WebKit workspace
(
scripts/web-workspace-ios.sh
)
ci_import_env

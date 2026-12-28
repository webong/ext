#!/usr/bin/env bash
# runtime/swift runs the SDK, Objective-C, shared live-peer, Swift/Java mobile peer and app-owned
# WebView checks on macOS.
. "$(dirname "$0")/../lib.sh"
(
export EXT_CROSSLANG_CHECKS="swift" EXT_CROSSLANG_SUITE=0
scripts/plugin-crosslang.sh
ci_ext_libraries
scripts/peer-cases-macos.sh --jobs 4
scripts/mobile-peer-interop.sh
scripts/webview-peer-macos.sh
)
ci_import_env

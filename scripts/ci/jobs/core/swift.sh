#!/usr/bin/env bash
# core/swift: the Swift SDK (pkg/ext-darwin): its package tests and the Objective-C check.
. "$(dirname "$0")/../lib.sh"
(
export EXT_CROSSLANG_CHECKS="swift" EXT_CROSSLANG_SUITE=0
scripts/plugin-crosslang.sh
)
ci_import_env

#!/usr/bin/env bash
# runtime/java: the Java SDK (pkg/ext-android) over JNI on the JVM.
. "$(dirname "$0")/../lib.sh"
(
export EXT_CROSSLANG_CHECKS="java" EXT_CROSSLANG_SUITE=0
scripts/plugin-crosslang.sh
)
ci_import_env

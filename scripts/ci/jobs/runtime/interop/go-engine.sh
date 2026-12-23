#!/usr/bin/env bash
# runtime/interop go-engine: the cross-language suite (tests/crosslang), every language's guests and
# hosts against each other, with the Go side on the Go engine. Linkage plays no part here, so it
# runs once per OS; runtime/interop c-engine runs the suite on the C engine for each linkage.
. "$(dirname "$0")/../../lib.sh"
ci_install_zig

export EXT_CROSSLANG_CHECKS=""
scripts/plugin-crosslang.sh

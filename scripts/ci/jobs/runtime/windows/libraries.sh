#!/usr/bin/env bash
# runtime/windows/libraries: drafted from .github/workflows/dotnet-windows.yml (job tests).
. "$(dirname "$0")/../../lib.sh"

# (action actions/checkout@v5)

# (action actions/setup-dotnet@v5)

# The desktop provider's tests host a scripted guest with the engine.
ci_ext_libraries
export EXT_HOST_LIBRARY="$EXT_PLEDGE_LIBRARY"

# Tests
(
scripts/lang/dotnet.sh test
)
ci_import_env

# Pack
(
scripts/lang/dotnet.sh pack
)
ci_import_env

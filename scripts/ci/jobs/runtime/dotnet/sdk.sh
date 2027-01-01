#!/usr/bin/env bash
# runtime/dotnet/sdk: the .NET guest SDK (pkg/ext-dotnet/EXT.IO.Guest) against the fixtures and the Go suites.
. "$(dirname "$0")/../../lib.sh"

(
scripts/lang/csharp.sh test
)
ci_import_env

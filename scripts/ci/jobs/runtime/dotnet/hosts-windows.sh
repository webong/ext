#!/usr/bin/env bash
# runtime/dotnet/hosts-windows: the shared host cases (lib/pledge/testdata/v1/host-cases.json) on the csharp host, with MinGW-w64 or MSVC.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases csharp

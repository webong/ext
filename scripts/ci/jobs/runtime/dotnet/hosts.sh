#!/usr/bin/env bash
# runtime/dotnet/hosts: the shared host cases (lib/pledge/testdata/v1/host-cases.json) on the csharp host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases csharp

#!/usr/bin/env bash
# core/dotnet/hosts: the shared host cases (lib/plugin/testdata/v1/host-cases.json) on the csharp host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases csharp

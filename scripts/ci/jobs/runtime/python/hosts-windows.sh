#!/usr/bin/env bash
# runtime/python/hosts-windows: the shared host cases (lib/pledge/testdata/v1/host-cases.json) on the python host, with MinGW-w64 or MSVC.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases python

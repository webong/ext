#!/usr/bin/env bash
# runtime/python/hosts: the shared host cases (lib/pledge/testdata/v1/host-cases.json) on the python host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases python

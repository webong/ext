#!/usr/bin/env bash
# core/python/hosts: the shared host cases (lib/plugin/testdata/v1/host-cases.json) on the python host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases python

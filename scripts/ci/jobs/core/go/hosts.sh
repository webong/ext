#!/usr/bin/env bash
# core/go/hosts: the shared host cases (lib/plugin/testdata/v1/host-cases.json) on the go host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases go

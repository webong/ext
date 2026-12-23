#!/usr/bin/env bash
# runtime/lua/hosts: the shared host cases (lib/pledge/testdata/v1/host-cases.json) on the lua host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases lua

#!/usr/bin/env bash
# engine/php/hosts: the shared host cases (lib/pledge/testdata/v1/host-cases.json) on the php host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases php

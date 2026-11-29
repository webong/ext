#!/usr/bin/env bash
# core/php/hosts-windows: the shared host cases (lib/plugin/testdata/v1/host-cases.json) on the php host, with MinGW-w64 or MSVC.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases php

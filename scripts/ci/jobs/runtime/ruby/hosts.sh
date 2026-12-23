#!/usr/bin/env bash
# runtime/ruby/hosts: the shared host cases (lib/pledge/testdata/v1/host-cases.json) on the ruby host.
. "$(dirname "$0")/../../lib.sh"
ci_host_cases ruby

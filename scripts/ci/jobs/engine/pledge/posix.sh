#!/usr/bin/env bash
# engine/pledge/posix: drafted from .github/workflows/plugin-engine.yml (job posix).
. "$(dirname "$0")/../../lib.sh"

# (action actions/checkout@v5)

# (action actions/setup-go@v6)

# Both systems confine a program, so a runner that cannot is a failure and not a skip. Ubuntu lets no
# unprivileged program use the namespaces of a desktop of its own unless this is off.
export EXT_TEST_CONFINE=require
if [ "$(uname -s)" = Linux ]; then
  if [ -e /proc/sys/kernel/apparmor_restrict_unprivileged_userns ]; then
    sudo sysctl -w kernel.apparmor_restrict_unprivileged_userns=0
  fi
  export EXT_TEST_CONFINE_DESKTOP=1
fi

# Build the engine and run its tests
(
scripts/pledge-test.sh "$RUNNER_TEMP/engine"
)
ci_import_env

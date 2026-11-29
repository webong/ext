#!/usr/bin/env bash
# base/ext/integration: the ext installer and the native integration tests (tests/native_test.sh, tests/native_installer_test.sh).
. "$(dirname "$0")/../../lib.sh"

# (action actions/checkout@v5)

# (action actions/setup-go@v6)

# ./tests/native_test.sh
(
./tests/native_test.sh
)
ci_import_env

# ./tests/native_installer_test.sh
(
./tests/native_installer_test.sh
)
ci_import_env

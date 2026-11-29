#!/usr/bin/env bash
# base/ext/acceptance: the ext command on each OS: package acceptance (the staged CLI and guests run outside the
# workspace against the canonical C engine and ledger), the cmd/ext module, the CLI and the product package
# entrypoints, and on Windows the source installer.
. "$(dirname "$0")/../../lib.sh"

# Required package acceptance: builds the canonical engine; no optional module skips.
(
EXT_ACCEPTANCE_BUILD_DIR="$RUNNER_TEMP/ext-native-engines" EXT_ACCEPTANCE_ENV_FILE="$GITHUB_ENV" bash scripts/package-acceptance.sh
python3 -m unittest discover -s scripts -p 'test_stage_cli_engine.py'
)
ci_import_env

# Test the cmd/ext module
(
cd cmd/ext && go test ./...
)
ci_import_env

# Build the sole public CLI and its private product package entrypoints.
(
go build ./cmd/ext ./src/ctx/plugin ./src/ctn/plugin ./src/cto/plugin
)
ci_import_env

# Test Windows source installer
if [ "$RUNNER_OS" = Windows ]; then
(
ci_pwsh <<'PWSH'
./tests/windows_native_test.ps1
PWSH
)
ci_import_env
fi

# Test Windows source installer (Windows PowerShell 5.1)
if [ "$RUNNER_OS" = Windows ]; then
(
ci_powershell <<'PS'
if ($PSVersionTable.PSEdition -ne 'Desktop') { throw "expected Windows PowerShell, got $($PSVersionTable.PSEdition) $($PSVersionTable.PSVersion)" }
"Windows PowerShell $($PSVersionTable.PSVersion)"
./tests/windows_native_test.ps1
PS
)
ci_import_env
fi

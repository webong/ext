#!/usr/bin/env bash
# base/ext: the ext command on each OS: package acceptance (the staged CLI and guests run outside the
# workspace against the canonical C engine and ledger), the product programs, the Windows source installer on Windows, and the installer and native integration tests
# elsewhere.
. "$(dirname "$0")/../lib.sh"

# Required package acceptance: builds the canonical engine; no optional module skips.
(
EXT_ACCEPTANCE_BUILD_DIR="$RUNNER_TEMP/ext-native-engines" EXT_ACCEPTANCE_ENV_FILE="$GITHUB_ENV" bash scripts/package-acceptance.sh
python3 -m unittest discover -s scripts -p 'test_stage_cli_engine.py'
)
ci_import_env

# Build the three product programs (each is its own CLI, never an ext command; ctn and cto are also the
# guests of their packages). The ext command is C++ (bin/cmd) and is built and tested by base/cmd.
(
go build -o /dev/null ./src/ctx && go build -o /dev/null ./src/ctn && go build -o /dev/null ./src/cto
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

# The installer and the native integration tests (not on Windows), in the environment they had in a
# job of their own: without the libraries package acceptance exported.
if [ "$RUNNER_OS" != Windows ]; then
(
unset EXT_PLEDGE_LIBRARY EXT_ACCEPTANCE_LIBRARY EXT_LEDGER_LIBRARY
./tests/native_test.sh
./tests/native_installer_test.sh
)
ci_import_env
fi

#!/usr/bin/env bash
# base/ext: the ext command on each OS: package acceptance (the staged CLI and guests run outside the
# workspace against the canonical C engine and ledger), the cmd/ext module, the CLI and the product package
# entrypoints, the Windows source installer on Windows, and the installer and native integration tests
# elsewhere.
. "$(dirname "$0")/../lib.sh"

# Required package acceptance: builds the canonical engine; no optional module skips.
(
if [ "$RUNNER_OS" = Linux ]; then
  if ! [ -f /usr/include/sqlite3.h ]; then
    sudo apt-get update -qq
    sudo apt-get install -y -qq libsqlite3-dev
  fi
  export EXT_ACCEPTANCE_SQLITE=ON
fi
EXT_ACCEPTANCE_BUILD_DIR="$RUNNER_TEMP/ext-native-engines" EXT_ACCEPTANCE_ENV_FILE="$GITHUB_ENV" bash scripts/package-acceptance.sh
python3 -m unittest discover -s scripts -p 'test_stage_cli_engine.py'
)
ci_import_env

# Test the cmd/ext module
(
cd cmd/ext && go test ./...
)
ci_import_env

# Build the ext command and the three product programs (each is its own CLI and its own Ext package guest).
(
go build -o /dev/null ./cmd/ext && go build -o /dev/null ./src/ctx && go build -o /dev/null ./src/ctn && go build -o /dev/null ./src/cto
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
unset EXT_PLUGIN_LIBRARY EXT_ACCEPTANCE_LIBRARY EXT_LEDGER_LIBRARY
./tests/native_test.sh
./tests/native_installer_test.sh
)
ci_import_env
fi

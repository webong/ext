#!/usr/bin/env bash
# base/cmd: the C++ implementation of the ext command (bin/cmd), built with CMake against lib/plugin and lib/ledger,
# then its unit tests and end-to-end scripts on the real binary (Python guests from pkg/ext-python).
. "$(dirname "$0")/../lib.sh"

# HTTPS downloads use the system libcurl; the download test needs it. macOS has it in the platform.
(
if [ "$RUNNER_OS" = Linux ] && ! pkg-config --exists libcurl 2>/dev/null; then
  sudo apt-get update
  sudo apt-get install -y libcurl4-openssl-dev
fi
)

# Build the command, with the engine and ledger it links statically
(
cmake -S bin/cmd -B "$RUNNER_TEMP/ext-cli" -DCMAKE_BUILD_TYPE=Release
cmake --build "$RUNNER_TEMP/ext-cli" --parallel
)

# Test it
(
ctest --test-dir "$RUNNER_TEMP/ext-cli" --output-on-failure
)
ci_import_env

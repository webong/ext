#!/usr/bin/env bash
# runtime/windows/peer: builds the sealed Windows surface and WebView2 peer guests and drives them
# through ext on a Windows desktop (scripts/windows-peer-acceptance.ps1). The cell keeps the
# candidate packages it built as the artifact windows-peer-candidates.
. "$(dirname "$0")/../../lib.sh"

if [ "$RUNNER_OS" = Windows ]; then
(
ci_pwsh <<'PWSH'
scripts/windows-peer-acceptance.ps1 -OutputDir ci-out/windows-peer
PWSH
)
ci_import_env
fi

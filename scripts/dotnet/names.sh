#!/usr/bin/env bash
# Every .NET namespace of ext is EXT.IO.Guest, EXT.IO.Host, EXT.IO.Libraries or EXT.IO.Kit.<Area>, and every
# project is named EXT.IO.* (AGENTS.md, "Names in every language"). Prints what breaks the rule and fails.
set -euo pipefail
cd "$(dirname "$0")/../.."

bad="$(
  # WebView2SdkFakes.cs stands in for Microsoft's SDK, so it declares Microsoft's namespace.
  git ls-files 'pkg/ext-dotnet/*.cs' 'pkg/ext-windows/*.cs' | grep -v '/WebView2SdkFakes\.cs$' |
    xargs grep -nE '^[^A-Za-z]*namespace ' |
    grep -vE 'namespace EXT\.IO\.(Guest|Host|Libraries|Kit\.[A-Z][A-Za-z]*)([^A-Za-z]|$)' || true
  git ls-files 'pkg/ext-dotnet/*.csproj' 'pkg/ext-windows/*.csproj' | grep -vE '/EXT\.IO\.[^/]*$' || true
)"
if [[ -n "$bad" ]]; then
  echo "these do not follow ext's .NET names:" >&2
  echo "$bad" >&2
  exit 1
fi

#!/usr/bin/env bash
# runtime/windows/desktop: the Windows .NET system and WebView2 libraries, and their NuGet packages.
# (Split out of what was runtime/native/native; the steps are unchanged.)
. "$(dirname "$0")/../../lib.sh"

# The desktop provider hosts the guest in its VM with the engine.
ci_ext_libraries
export EXT_HOST_LIBRARY="$EXT_PLEDGE_LIBRARY"

# Validate Windows system and WebView2 libraries
if [ "$RUNNER_OS" = Windows ]; then
(
ci_pwsh <<'PWSH'
dotnet build pkg/ext-windows/act/capture/audio/EXT.IO.Windows.Audio.csproj
dotnet run --project pkg/ext-windows/act/capture/audio/Tests/EXT.IO.Windows.Audio.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/clipboard/EXT.IO.Windows.Clipboard.csproj
dotnet run --project pkg/ext-windows/act/clipboard/Tests/EXT.IO.Windows.Clipboard.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/clipboard/Guest/EXT.IO.Windows.Clipboard.Guest.csproj
dotnet build pkg/ext-windows/act/desktop/EXT.IO.Windows.Desktop.csproj
dotnet run --project pkg/ext-windows/act/desktop/Tests/EXT.IO.Windows.Desktop.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/desktop/Guest/EXT.IO.Windows.Desktop.Guest.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/terminal/Guest/EXT.IO.Windows.Terminal.Guest.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$env:EXT_TERMINAL_CONFINE = 'require'
python scripts/terminal-cases.py pkg/ext-windows/act/terminal/Guest/bin/Debug/net8.0-windows/EXT.IO.Windows.Terminal.Guest.exe run
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/net/Guest/EXT.IO.Windows.Network.Guest.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet run --project pkg/ext-windows/act/capture/surface/Tests/EXT.IO.Windows.Surface.Tests.csproj -- --require-pointer-interactive
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet run --project pkg/ext-windows/net/Tests/EXT.IO.Windows.Network.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/int/model/EXT.IO.Windows.ML.csproj
dotnet run --project pkg/ext-windows/int/model/Tests/EXT.IO.Windows.ML.Tests.csproj
dotnet build pkg/ext-windows/web/EXT.IO.Windows.Web.csproj
dotnet run --project pkg/ext-windows/web/Tests/EXT.IO.Windows.Web.Tests.csproj
PWSH
)
ci_import_env
fi

# Pack the .NET libraries
if [ "$RUNNER_OS" = Windows ]; then
(
ci_pwsh <<'PWSH'
$out = Join-Path $env:RUNNER_TEMP 'nupkg'
foreach ($project in @(
    'pkg/ext-windows/act/capture/audio/EXT.IO.Windows.Audio.csproj',
    'pkg/ext-windows/act/clipboard/EXT.IO.Windows.Clipboard.csproj',
    'pkg/ext-windows/act/desktop/EXT.IO.Windows.Desktop.csproj',
    'pkg/ext-windows/act/terminal/EXT.IO.Windows.Terminal.csproj',
    'pkg/ext-windows/act/capture/surface/EXT.IO.Windows.Surface.csproj',
    'pkg/ext-windows/net/EXT.IO.Windows.Network.csproj',
    'pkg/ext-windows/web/EXT.IO.Windows.Web.csproj',
    'pkg/ext-windows/int/model/EXT.IO.Windows.ML.csproj')) {
  dotnet pack $project -c Release -p:Version=0.0.0-ci -o $out
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
if ((Get-ChildItem $out -Filter *.nupkg).Count -ne 8) { throw 'expected eight packages' }
PWSH
)
ci_import_env
fi

# Verify the sealed display-pointer package through the C-backed Ext host.
if [ "$RUNNER_OS" = Windows ]; then
(
scripts/pointer-provider.sh
)
ci_import_env
fi

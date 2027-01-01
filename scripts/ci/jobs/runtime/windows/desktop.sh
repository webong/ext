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
dotnet build pkg/ext-windows/act/capture/audio/Ext.Audio.Windows.csproj
dotnet run --project pkg/ext-windows/act/capture/audio/Tests/Ext.Audio.Windows.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/clipboard/Ext.Clipboard.Windows.csproj
dotnet run --project pkg/ext-windows/act/clipboard/Tests/Ext.Clipboard.Windows.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/clipboard/Guest/Ext.System.Clipboard.Guest.csproj
dotnet build pkg/ext-windows/act/desktop/Ext.Desktop.Windows.csproj
dotnet run --project pkg/ext-windows/act/desktop/Tests/Ext.Desktop.Windows.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/desktop/Guest/Ext.System.Desktop.Guest.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/act/terminal/Guest/Ext.System.Terminal.Guest.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$env:EXT_TERMINAL_CONFINE = 'require'
python scripts/terminal-cases.py pkg/ext-windows/act/terminal/Guest/bin/Debug/net8.0-windows/Ext.System.Terminal.Guest.exe run
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/net/Guest/Ext.System.Network.Guest.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet run --project pkg/ext-windows/act/capture/surface/Tests/Ext.System.Windows.Tests.csproj -- --require-pointer-interactive
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet run --project pkg/ext-windows/net/Tests/Ext.Network.Windows.Tests.csproj
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
dotnet build pkg/ext-windows/int/model/Ext.ML.Windows.csproj
dotnet run --project pkg/ext-windows/int/model/Tests/Ext.ML.Windows.Tests.csproj
dotnet build pkg/ext-windows/web/Ext.Web.Windows.csproj
dotnet run --project pkg/ext-windows/web/Tests/Ext.Web.Windows.Tests.csproj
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
    'pkg/ext-windows/act/capture/audio/Ext.Audio.Windows.csproj',
    'pkg/ext-windows/act/clipboard/Ext.Clipboard.Windows.csproj',
    'pkg/ext-windows/act/desktop/Ext.Desktop.Windows.csproj',
    'pkg/ext-windows/act/terminal/Ext.Terminal.Windows.csproj',
    'pkg/ext-windows/act/capture/surface/Ext.System.Windows.csproj',
    'pkg/ext-windows/net/Ext.Network.Windows.csproj',
    'pkg/ext-windows/web/Ext.Web.Windows.csproj',
    'pkg/ext-windows/int/model/Ext.ML.Windows.csproj')) {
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

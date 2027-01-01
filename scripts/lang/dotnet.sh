#!/usr/bin/env bash
# The Windows .NET system libraries (audio, clipboard, surface, network, model, WebView2). Needs the .NET 8 SDK;
# the tests run on Windows, and the desktop's need the engine: name its library in EXT_HOST_LIBRARY.
#   test   every test project; tests that need a device or a clipboard skip and say why
#   pack   pack the NuGet libraries at 0.0.0-ci and check no package carries its tests
. "$(dirname "$0")/common.sh"

lang_cmd_test() {
  scripts/dotnet/names.sh
  dotnet run --project pkg/ext-windows/act/capture/audio/Tests/EXT.IO.Windows.Audio.Tests.csproj
  dotnet run --project pkg/ext-windows/act/clipboard/Tests/EXT.IO.Windows.Clipboard.Tests.csproj
  dotnet run --project pkg/ext-windows/act/desktop/Tests/EXT.IO.Windows.Desktop.Tests.csproj
  dotnet run --project pkg/ext-windows/act/privilege/Tests/EXT.IO.Windows.Privilege.Tests.csproj
  dotnet run --project pkg/ext-windows/act/capture/surface/Tests/EXT.IO.Windows.Surface.Tests.csproj
  dotnet run --project pkg/ext-windows/net/Tests/EXT.IO.Windows.Network.Tests.csproj
  dotnet run --project pkg/ext-windows/int/model/Tests/EXT.IO.Windows.ML.Tests.csproj
  dotnet run --project pkg/ext-windows/web/Tests/EXT.IO.Windows.Web.Tests.csproj
  dotnet build pkg/ext-windows/act/capture/audio/Guest/EXT.IO.Windows.Audio.Guest.csproj
  dotnet build pkg/ext-windows/act/clipboard/Guest/EXT.IO.Windows.Clipboard.Guest.csproj
  dotnet build pkg/ext-windows/act/desktop/Guest/EXT.IO.Windows.Desktop.Guest.csproj
  dotnet build pkg/ext-windows/act/terminal/Guest/EXT.IO.Windows.Terminal.Guest.csproj
  dotnet build pkg/ext-windows/net/Guest/EXT.IO.Windows.Network.Guest.csproj
}

lang_cmd_pack() {
  local out project package
  lang_temp
  out="$LANG_TEMP/nupkg"
  for project in \
    pkg/ext-windows/act/capture/audio/EXT.IO.Windows.Audio.csproj \
    pkg/ext-windows/act/clipboard/EXT.IO.Windows.Clipboard.csproj \
    pkg/ext-windows/act/desktop/EXT.IO.Windows.Desktop.csproj \
    pkg/ext-windows/act/terminal/EXT.IO.Windows.Terminal.csproj \
    pkg/ext-windows/act/privilege/EXT.IO.Windows.Privilege.csproj \
    pkg/ext-windows/act/capture/surface/EXT.IO.Windows.Surface.csproj \
    pkg/ext-windows/net/EXT.IO.Windows.Network.csproj \
    pkg/ext-windows/web/EXT.IO.Windows.Web.csproj \
    pkg/ext-windows/int/model/EXT.IO.Windows.ML.csproj; do
    dotnet pack "$project" -c Release -p:Version=0.0.0-ci -o "$out"
  done
  # The packages hold the libraries only, not their tests.
  for package in "$out"/*.nupkg; do
    if unzip -l "$package" | grep -q Tests; then echo "$package includes its tests" >&2; exit 1; fi
  done
}

lang_main "$0" "$@"

[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDir)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$OutputDir = [System.IO.Path]::GetFullPath($OutputDir)
$plugin = Join-Path $OutputDir plugin
$ledger = Join-Path $OutputDir ledger
$packages = Join-Path $OutputDir packages
$guestOut = Join-Path $OutputDir guest
New-Item -ItemType Directory -Force $packages | Out-Null

Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    cmake -S lib/pledge -B $plugin -A x64 -DEXT_BUILD_SHARED=ON
    cmake --build $plugin --config Release --target ext_pledge_host_shared ext_peer_test --parallel
    cmake -S lib/ledger -B $ledger -A x64 -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=OFF
    cmake --build $ledger --config Release --target ext_ledger_shared --parallel
    $env:EXT_PLEDGE_LIBRARY = (Get-Item (Join-Path $plugin 'Release/ext_pledge_host.dll')).FullName
    $env:EXT_LEDGER_LIBRARY = (Get-Item (Join-Path $ledger 'Release/ext_ledger.dll')).FullName

    & (Join-Path $plugin 'Release/ext_peer_test.exe')

    $failures = [System.Collections.Generic.List[string]]::new()
    try {
        Write-Host 'Windows surface guest'
        $extBuild = Join-Path $OutputDir 'ext-cli'
        cmake -S bin/cmd -B $extBuild -A x64 -DEXT_CLI_BUILD_TESTS=OFF
        cmake --build $extBuild --config Release --target ext --parallel
        $env:EXT_SURFACE_EXT = (Get-Item (Join-Path $extBuild 'Release/ext.exe')).FullName

        $surface = 'pkg/ext-windows/act/capture/surface'
        dotnet publish "$surface/Guest/EXT.IO.Windows.Surface.Guest.csproj" -c Release -r win-x64 --self-contained true `
            -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true `
            "-p:ExtPledgeLibrary=$env:EXT_PLEDGE_LIBRARY" "-p:ExtLedgerLibrary=$env:EXT_LEDGER_LIBRARY" -o $guestOut
        $package = Join-Path $packages system.surface.windows
        python scripts/release/pack-resource-guest.py "$surface/Guest/ext.json" `
            (Join-Path $guestOut 'EXT.IO.Windows.Surface.Guest.exe') $package windows amd64
        $env:EXT_SURFACE_PACKAGE = "$package.zip"

        dotnet run --project "$surface/Tests/EXT.IO.Windows.Surface.Tests.csproj" -- --require-package-peer
    }
    catch {
        $failures.Add("Surface guest: $_")
        Write-Warning $failures[-1]
    }
    try {
        Write-Host 'App-owned WebView2'
        $version = "0.0.0-windows-peer.$env:GITHUB_RUN_ID"
        if (-not $env:GITHUB_RUN_ID) { $version = '0.0.0-windows-peer.local' }
        dotnet pack pkg/ext-dotnet/EXT.IO.Host/EXT.IO.Host.csproj -c Release -p:Version=$version -o $packages
        dotnet pack pkg/ext-windows/web/EXT.IO.Windows.Web.csproj -c Release -p:Version=$version -o $packages
        $webFixture = 'pkg/ext-windows/web/Tests/NativePeer/EXT.IO.Windows.Web.NativePeer.csproj'
        $nugetConfig = Join-Path $OutputDir NuGet.Config
        dotnet new nugetconfig --output $OutputDir --force
        dotnet nuget add source $packages --name ExtCandidates --configfile $nugetConfig
        dotnet restore $webFixture -p:FixturePackageVersion=$version --configfile $nugetConfig
        dotnet run --project $webFixture --no-restore -p:FixturePackageVersion=$version
    }
    catch {
        $failures.Add("WebView2: $_")
        Write-Warning $failures[-1]
    }
    if ($failures.Count) { throw ($failures -join [Environment]::NewLine) }
}
finally {
    Pop-Location
}

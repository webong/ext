[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidatePattern('^ext-windows-v[0-9]+\.[0-9]+\.[0-9]+$')]
    [string]$WindowsTag,
    [Parameter(Mandatory)]
    [ValidatePattern('^ext-dotnet-v[0-9]+\.[0-9]+\.[0-9]+$')]
    [string]$DotnetTag,
    [Parameter(Mandatory)]
    [ValidatePattern('^ext-v[0-9]+\.[0-9]+\.[0-9]+$')]
    [string]$CliTag
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

$repo = if ($env:EXT_REPO) { $env:EXT_REPO } elseif ($env:GITHUB_REPOSITORY) { $env:GITHUB_REPOSITORY } else { 'webong/ext' }
$root = Split-Path -Parent $PSScriptRoot
$work = [System.IO.Directory]::CreateTempSubdirectory('ext-published-windows-peers-').FullName
$windowsVersion = $WindowsTag.Substring('ext-windows-v'.Length)
$dotnetVersion = $DotnetTag.Substring('ext-dotnet-v'.Length)

function Get-VerifiedReleaseAssets([string]$Tag, [string]$Directory, [string[]]$Assets) {
    $patterns = @('--pattern', 'checksums.txt')
    foreach ($asset in $Assets) { $patterns += @('--pattern', $asset) }
    gh release download $Tag --repo $repo --dir $Directory @patterns
    $checksums = Get-Content (Join-Path $Directory 'checksums.txt')
    foreach ($asset in $Assets) {
        $pattern = "^([a-fA-F0-9]{64}) [ *]$([regex]::Escape($asset))$"
        $entries = @($checksums | Where-Object { $_ -match $pattern })
        if ($entries.Count -ne 1) { throw "Expected one published checksum for $Tag/$asset" }
        $expected = $entries[0].Substring(0, 64)
        $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Directory $asset)).Hash
        if ($expected -ne $actual) { throw "Checksum mismatch for $Tag/$asset" }
        Write-Host "Verified $Tag/$asset"
    }
}

function Invoke-ReleasedConsumer([string]$Directory, [string]$WindowsPackage, [switch]$WindowsForms) {
    $desktop = if ($WindowsForms) { '<FrameworkReference Include="Microsoft.WindowsDesktop.App.WindowsForms" />' } else { '' }
    $project = Join-Path $Directory 'PublishedPeer.csproj'
    @"
<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net8.0-windows</TargetFramework>
    <Nullable>enable</Nullable>
    <ImplicitUsings>enable</ImplicitUsings>
  </PropertyGroup>
  <ItemGroup>
    $desktop
    <PackageReference Include="$WindowsPackage" Version="[$windowsVersion]" />
    <PackageReference Include="ExtIO.Host" Version="[$dotnetVersion]" />
  </ItemGroup>
</Project>
"@ | Set-Content -LiteralPath $project -Encoding UTF8

    Push-Location $Directory
    try {
        dotnet restore $project --configfile $nugetConfig
        dotnet run --project $project --configuration Release --no-restore
    }
    finally {
        Pop-Location
    }
}

try {
    $windows = Join-Path $work 'windows'
    $dotnet = Join-Path $work 'dotnet'
    $cli = Join-Path $work 'cli'
    $surfaceAsset = 'system.surface.windows.zip'
    $cliAsset = 'ext-windows-amd64.zip'
    Get-VerifiedReleaseAssets $WindowsTag $windows @(
        $surfaceAsset,
        "Ext.System.Windows.$windowsVersion.nupkg",
        "Ext.Web.Windows.$windowsVersion.nupkg"
    )
    Get-VerifiedReleaseAssets $DotnetTag $dotnet @("ExtIO.Host.$dotnetVersion.nupkg")
    Get-VerifiedReleaseAssets $CliTag $cli @($cliAsset)
    Expand-Archive -LiteralPath (Join-Path $cli $cliAsset) -DestinationPath $cli

    $env:EXT_SURFACE_EXT = (Get-Item (Join-Path $cli 'ext/bin/ext.exe')).FullName
    $env:EXT_PLUGIN_LIBRARY = (Get-Item (Join-Path $cli 'ext/bin/ext-lib/ext_plugin_host.dll')).FullName
    $env:EXT_LEDGER_LIBRARY = (Get-Item (Join-Path $cli 'ext/bin/ext-lib/ext_ledger.dll')).FullName
    $env:EXT_SURFACE_PACKAGE = Join-Path $windows $surfaceAsset
    $env:NUGET_PACKAGES = Join-Path $work 'nuget'
    $nugetConfig = Join-Path $work 'NuGet.Config'
    $windowsSource = [System.Security.SecurityElement]::Escape($windows)
    $dotnetSource = [System.Security.SecurityElement]::Escape($dotnet)
    @"
<?xml version="1.0" encoding="utf-8"?>
<configuration>
  <packageSources>
    <clear />
    <add key="windows-release" value="$windowsSource" />
    <add key="dotnet-release" value="$dotnetSource" />
    <add key="nuget.org" value="https://api.nuget.org/v3/index.json" />
  </packageSources>
  <packageSourceMapping>
    <packageSource key="windows-release"><package pattern="Ext.*" /></packageSource>
    <packageSource key="dotnet-release"><package pattern="ExtIO.Host" /></packageSource>
    <packageSource key="nuget.org"><package pattern="*" /></packageSource>
  </packageSourceMapping>
</configuration>
"@ | Set-Content -LiteralPath $nugetConfig -Encoding UTF8

    $surfaceConsumer = New-Item -ItemType Directory -Path (Join-Path $work 'surface-consumer')
    $surfaceTests = Join-Path $root 'pkg/ext-windows/act/capture/surface/Tests'
    Copy-Item -LiteralPath (Join-Path $surfaceTests 'NativeFixture.cs'), (Join-Path $surfaceTests 'PackagePeerFixture.cs') -Destination $surfaceConsumer.FullName
    'await NativeFixture.Run(required: true, packagePeer: true);' |
        Set-Content -LiteralPath (Join-Path $surfaceConsumer.FullName 'Program.cs')
    Invoke-ReleasedConsumer $surfaceConsumer.FullName 'Ext.System.Windows'

    $webConsumer = New-Item -ItemType Directory -Path (Join-Path $work 'webview-consumer')
    Copy-Item -LiteralPath (Join-Path $root 'pkg/ext-windows/web/Tests/NativePeer/Program.cs') -Destination $webConsumer.FullName
    Invoke-ReleasedConsumer $webConsumer.FullName 'Ext.Web.Windows' -WindowsForms
}
finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}

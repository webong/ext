# Installs ctx, ctn and cto, or the ones named, from this source checkout as Ext packages under
# $BinDir\ext-packages, so `ext ctx` and the like dispatch to them. install.ps1 installs ext alone.
[CmdletBinding()]
param(
    [string]$BinDir = $(if ($env:EXT_BIN_DIR) { $env:EXT_BIN_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs\ext\bin' }),
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Products
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Products) { $Products = @('ctx', 'ctn', 'cto') }
if (-not (Get-Command go -ErrorAction SilentlyContinue)) { throw 'Go is required to build a product.' }
# ext seals each product (ext package seal); EXT_CLI names one, else the installed one is used.
$ext = $env:EXT_CLI
if (-not $ext) {
    $ext = Join-Path $BinDir 'ext.exe'
    if (-not (Test-Path $ext)) {
        $found = Get-Command ext -ErrorAction SilentlyContinue
        if (-not $found) { throw 'Install ext first (install.ps1); it seals each product.' }
        $ext = $found.Source
    }
}
$architecture = (& go env GOARCH).Trim()
Push-Location $root
try {
    foreach ($product in $Products) {
        if ($product -notin @('ctx', 'ctn', 'cto')) { throw "Unknown product $product." }
        $packageDir = Join-Path $BinDir "ext-packages\ext%2f$product"
        if (Test-Path $packageDir) { Remove-Item $packageDir -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $packageDir | Out-Null
        $guest = Join-Path $packageDir "$product.exe"
        $env:CGO_ENABLED = '0'
        & go build -trimpath -ldflags '-s -w' -o $guest "./src/$product"
        if ($LASTEXITCODE -ne 0) { throw "Building $product failed." }
        Copy-Item (Join-Path $root "src\$product\package.json") (Join-Path $packageDir 'ext.json')
        & $ext package seal $packageDir --os windows --arch $architecture --version dev | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "Sealing $product failed." }
        Write-Host "Installed $product as an Ext package in $BinDir\ext-packages"
    }
} finally { Pop-Location }

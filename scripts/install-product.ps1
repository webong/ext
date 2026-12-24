# Installs ctx, ctn and cto, or the ones named, from this source checkout. Each is a program and goes
# beside ext in $BinDir; it is not an ext command. ctn and cto also serve capability contracts
# (ext.content.verify/v1, ext.sandbox.admission/v1), so each is sealed and installed into the Ext
# package store as well; trusting it is left to you (ext package trust). install.ps1 installs ext alone.
[CmdletBinding()]
param(
    [string]$BinDir = $(if ($env:EXT_BIN_DIR) { $env:EXT_BIN_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs\ext\bin' }),
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Products
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Products) { $Products = @('ctx', 'ctn', 'cto') }
foreach ($product in $Products) { if ($product -notin @('ctx', 'ctn', 'cto')) { throw "Unknown product $product." } }
if (-not (Get-Command go -ErrorAction SilentlyContinue)) { throw 'Go is required to build a product.' }
# ext seals and installs each package; EXT_CLI names one, else the installed one is used.
$ext = $env:EXT_CLI
if (-not $ext) {
    $ext = Join-Path $BinDir 'ext.exe'
    if (-not (Test-Path $ext)) {
        $found = Get-Command ext -ErrorAction SilentlyContinue
        if (-not $found) { throw 'Install ext first (install.ps1); it installs each package.' }
        $ext = $found.Source
    }
}
$architecture = (& go env GOARCH).Trim()
$temporary = Join-Path ([System.IO.Path]::GetTempPath()) ("ext-product-" + [guid]::NewGuid())
New-Item -ItemType Directory -Force -Path $temporary, $BinDir | Out-Null
Push-Location $root
try {
    # cto before ctn: ctn requires the admission cto serves.
    foreach ($product in @('ctx', 'cto', 'ctn') | Where-Object { $_ -in $Products }) {
        $built = Join-Path $temporary "$product.exe"
        $env:CGO_ENABLED = '0'
        & go build -trimpath -ldflags '-s -w' -o $built "./src/$product"
        if ($LASTEXITCODE -ne 0) { throw "Building $product failed." }
        Copy-Item $built (Join-Path $BinDir "$product.exe") -Force
        Write-Host "Installed $product in $BinDir"
        $template = Join-Path $root "src\$product\package.json"
        if (-not (Test-Path $template)) { continue }
        $packageDir = Join-Path $temporary "package-$product"
        New-Item -ItemType Directory -Force -Path $packageDir | Out-Null
        Copy-Item $built (Join-Path $packageDir "$product.exe")
        Copy-Item $template (Join-Path $packageDir 'ext.json')
        & $ext package seal $packageDir --os windows --arch $architecture --version dev | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "Sealing $product failed." }
        $listed = (& $ext package list 2>$null) | ForEach-Object { ($_ -split '\s+')[0] }
        # A source build is always version dev, so a reinstall replaces the package (and its trust).
        if ($listed -contains "ext/$product") { & $ext package remove "ext/$product" --force | Out-Null }
        & $ext package install $packageDir
        if ($LASTEXITCODE -ne 0) { throw "Installing the $product package failed." }
    }
} finally {
    Pop-Location
    Remove-Item $temporary -Recurse -Force -ErrorAction SilentlyContinue
}

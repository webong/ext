# Installs ctx, ctn and cto, or the ones named, from this source checkout. Each is a program, never an
# ext command, and each is sealed from its src\<product>\package.json and installed as an Ext package.
# Trusting the package is left to you: `ext package trust ext/<product>` places the program beside ext
# (or in EXT_BIN_DIR) through its ext.launcher/v1 launcher, and untrust or remove takes it away. ctn and
# cto also serve capability contracts (ext.content.verify/v1, ext.sandbox.admission/v1) once trusted.
#
# -Program copies each program alone into $BinDir, with no package: it runs, but serves no contract
# and ext does not manage it. install.ps1 installs ext alone.
[CmdletBinding()]
param(
    [string]$BinDir = $(if ($env:EXT_BIN_DIR) { $env:EXT_BIN_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs\ext\bin' }),
    [switch]$Program,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Products
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Products) { $Products = @('ctx', 'ctn', 'cto') }
foreach ($product in $Products) { if ($product -notin @('ctx', 'ctn', 'cto')) { throw "Unknown product $product." } }
if (-not (Get-Command go -ErrorAction SilentlyContinue)) { throw 'Go is required to build a product.' }
# ext seals and installs each package; EXT_CLI names one, else the installed one is used.
$ext = $env:EXT_CLI
if (-not $Program -and -not $ext) {
    $ext = Join-Path $BinDir 'ext.exe'
    if (-not (Test-Path $ext)) {
        $found = Get-Command ext -ErrorAction SilentlyContinue
        if (-not $found) { throw 'Install ext first (install.ps1); it installs each package.' }
        $ext = $found.Source
    }
}
$architecture = (& go env GOARCH).Trim()
$temporary = Join-Path ([System.IO.Path]::GetTempPath()) ("ext-product-" + [guid]::NewGuid())
New-Item -ItemType Directory -Force -Path $temporary | Out-Null
Push-Location $root
try {
    # cto before ctn: ctn requires the admission cto serves.
    foreach ($product in @('ctx', 'cto', 'ctn') | Where-Object { $_ -in $Products }) {
        $built = Join-Path $temporary "$product.exe"
        $env:CGO_ENABLED = '0'
        & go build -trimpath -ldflags '-s -w' -o $built "./src/$product"
        if ($LASTEXITCODE -ne 0) { throw "Building $product failed." }
        if ($Program) {
            New-Item -ItemType Directory -Force -Path $BinDir | Out-Null
            Copy-Item $built (Join-Path $BinDir "$product.exe") -Force
            Write-Host "Installed $product in $BinDir (the program alone, no package)"
            continue
        }
        $packageDir = Join-Path $temporary "package-$product"
        New-Item -ItemType Directory -Force -Path $packageDir | Out-Null
        Copy-Item $built (Join-Path $packageDir "$product.exe")
        Copy-Item (Join-Path $root "src\$product\package.json") (Join-Path $packageDir 'ext.json')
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

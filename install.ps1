[CmdletBinding()]
param(
    [string]$BinDir = $(if ($env:EXT_BIN_DIR) { $env:EXT_BIN_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs\ext\bin' }),
    [string]$ConfigDir = $(if ($env:EXT_HOME) { $env:EXT_HOME } else { Join-Path $env:APPDATA 'ext' }),
    [string]$Version = $env:EXT_VERSION,
    [switch]$Ext
)
# Installs the ext CLI. The products (ctx, ctn, cto) are separate programs and are not installed here;
# scripts/install-product.ps1 installs one from a source checkout.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$temporary = Join-Path ([System.IO.Path]::GetTempPath()) ('ext-install-' + [guid]::NewGuid().ToString('N'))
$bundle = Join-Path $temporary 'ext'
try {
    New-Item -ItemType Directory -Force -Path $temporary | Out-Null
    if (Test-Path (Join-Path $root 'bin\cmd\CMakeLists.txt')) {
        New-Item -ItemType Directory -Force -Path (Join-Path $bundle 'bin') | Out-Null
        Push-Location $root
        try {
            if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { throw 'CMake and a C compiler are required for source installation.' }
            $cliBuild = Join-Path $temporary 'cli'
            $versionArgument = if ($Version) { @("-DEXT_VERSION=$Version") } else { @() }
            & cmake -S (Join-Path $root 'bin/cmd') -B $cliBuild -DEXT_CLI_BUILD_TESTS=OFF @versionArgument
            if ($LASTEXITCODE -ne 0) { throw 'Configuring ext failed.' }
            & cmake --build $cliBuild --target ext --config Release -j 4
            if ($LASTEXITCODE -ne 0) { throw 'Building ext failed.' }
            $cli = @('Release/ext.exe', 'ext.exe') | ForEach-Object { Join-Path $cliBuild $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
            if (-not $cli) { throw 'ext.exe missing.' }
            Copy-Item $cli (Join-Path $bundle 'bin\ext.exe')
            $engineBuild = Join-Path $temporary 'engine'
            & cmake -S (Join-Path $root 'lib/pledge') -B $engineBuild -DEXT_BUILD_SHARED=ON -DCMAKE_BUILD_TYPE=Release
            if ($LASTEXITCODE -ne 0) { throw 'Configuring the canonical engine failed.' }
            & cmake --build $engineBuild --target ext_pledge_host_shared --config Release -j 4
            if ($LASTEXITCODE -ne 0) { throw 'Building the canonical engine failed.' }
            $engineDLL = @('ext_pledge_host.dll', 'Release/ext_pledge_host.dll', 'libext_pledge_host.dll') | ForEach-Object { Join-Path $engineBuild $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
            if (-not $engineDLL) { throw 'Canonical engine DLL missing.' }
            $engineDir = Join-Path $bundle 'bin/ext-lib'
            New-Item -ItemType Directory -Force -Path $engineDir | Out-Null
            Copy-Item $engineDLL (Join-Path $engineDir 'ext_pledge_host.dll')
            Copy-Item (Join-Path $root 'lib/pledge/interface.json') $engineDir
            $ledgerBuild = Join-Path $temporary 'ledger'
            & cmake -S (Join-Path $root 'lib/ledger') -B $ledgerBuild -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=OFF -DCMAKE_BUILD_TYPE=Release
            if ($LASTEXITCODE -ne 0) { throw 'Configuring the C ledger failed.' }
            & cmake --build $ledgerBuild --target ext_ledger_shared --config Release -j 4
            if ($LASTEXITCODE -ne 0) { throw 'Building the C ledger failed.' }
            $ledgerDLL = @('ext_ledger.dll', 'Release/ext_ledger.dll', 'libext_ledger.dll') | ForEach-Object { Join-Path $ledgerBuild $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
            if (-not $ledgerDLL) { throw 'C ledger DLL missing.' }
            Copy-Item $ledgerDLL (Join-Path $engineDir 'ext_ledger.dll')
            Copy-Item (Join-Path $root 'lib/ledger/interface.json') (Join-Path $engineDir 'ledger-interface.json')
            $agendaBuild = Join-Path $temporary 'agenda'
            & cmake -S (Join-Path $root 'lib/agenda') -B $agendaBuild -DEXT_AGENDA_SHARED=ON -DCMAKE_BUILD_TYPE=Release
            if ($LASTEXITCODE -ne 0) { throw 'Configuring Agenda failed.' }
            & cmake --build $agendaBuild --target ext_agenda_shared --config Release -j 4
            if ($LASTEXITCODE -ne 0) { throw 'Building Agenda failed.' }
            $agendaDLL = @('ext_agenda.dll', 'Release/ext_agenda.dll', 'libext_agenda.dll') | ForEach-Object { Join-Path $agendaBuild $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
            if (-not $agendaDLL) { throw 'Agenda DLL missing.' }
            Copy-Item $agendaDLL (Join-Path $engineDir 'ext_agenda.dll')
            Copy-Item (Join-Path $root 'lib/agenda/interface.json') (Join-Path $engineDir 'agenda-interface.json')
        } finally { Pop-Location }
    } else {
        $releases = Invoke-RestMethod 'https://api.github.com/repos/webong/ext/releases?per_page=100'
        if (-not $Version) { $Version = ($releases | Where-Object { $_.tag_name -like 'ext-v*' } | Select-Object -First 1).tag_name }
        if (-not $Version) { throw 'No ext release was found.' }
        $Version = $Version -replace '^ext-v', '' -replace '^v', ''
        $architecture = if ([Environment]::Is64BitOperatingSystem -and $env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'amd64' }
        $asset = "ext-windows-$architecture.zip"
        $base = "https://github.com/webong/ext/releases/download/ext-v$Version"
        $archive = Join-Path $temporary $asset
        Invoke-WebRequest "$base/$asset" -OutFile $archive
        $checksums = Join-Path $temporary 'checksums.txt'
        Invoke-WebRequest "$base/checksums.txt" -OutFile $checksums
        $line = Get-Content $checksums | Where-Object { $_ -match "\s$([regex]::Escape($asset))$" } | Select-Object -First 1
        if (-not $line) { throw "Checksum missing for $asset." }
        $expected = ($line -split '\s+')[0].ToLowerInvariant()
        $actual = (Get-FileHash -Algorithm SHA256 $archive).Hash.ToLowerInvariant()
        if ($actual -ne $expected) { throw "Checksum mismatch for $asset." }
        Expand-Archive -Path $archive -DestinationPath $temporary
    }

    $binary = Join-Path $bundle 'bin\ext.exe'
    if (-not (Test-Path $binary)) { throw 'The ext bundle is incomplete.' }
    $engineDir = Join-Path $bundle 'bin/ext-lib'
    if (-not (Test-Path (Join-Path $engineDir 'ext_pledge_host.dll'))) { throw 'The ext bundle is missing its canonical engine.' }
    if (-not (Test-Path (Join-Path $engineDir 'ext_ledger.dll'))) { throw 'The ext bundle is missing its C ledger.' }
    $previousHome = $env:EXT_HOME
    $previousLibrary = $env:EXT_PLEDGE_LIBRARY
    $previousLedger = $env:EXT_LEDGER_LIBRARY
    try {
        $env:EXT_HOME = Join-Path $temporary 'verify-home'
        $env:EXT_PLEDGE_LIBRARY = ''
        $env:EXT_LEDGER_LIBRARY = ''
        & $binary package plan | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'Bundled canonical engine failed verification.' }
        & $binary version | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'The bundled ext failed verification.' }
    } finally {
        $env:EXT_HOME = $previousHome
        $env:EXT_PLEDGE_LIBRARY = $previousLibrary
        $env:EXT_LEDGER_LIBRARY = $previousLedger
    }
    New-Item -ItemType Directory -Force -Path $BinDir, $ConfigDir | Out-Null
    $target = Join-Path $BinDir 'ext.exe'
    if (Test-Path $target) {
        $installedVersion = @(& $target version 2>$null) -join "`n"
        if ($LASTEXITCODE -ne 0 -or $installedVersion -notmatch '^ext ') { throw "$target is not an ext executable." }
    }
    Copy-Item $binary $target -Force
    $targetEngine = Join-Path $BinDir 'ext-lib'
    New-Item -ItemType Directory -Force -Path $targetEngine | Out-Null
    Copy-Item (Join-Path $engineDir '*') $targetEngine -Force
    $env:EXT_HOME = $ConfigDir
    & $target commands | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'The installed ext failed verification.' }
    Write-Host "Installed ext in $BinDir"
} finally {
    if (Test-Path $temporary) { Remove-Item $temporary -Recurse -Force }
}

@echo off
setlocal
title Ryvo Tool v1.1.10 Setup
if not "%~1"=="-Elevated" (
  net session >nul 2>&1
  if errorlevel 1 (
    echo Requesting administrator rights...
    powershell -NoProfile -Command "try { Start-Process cmd -Verb RunAs -ArgumentList '/c \"\"%~f0\"\" -Elevated' } catch { exit 1 }"
    exit /b
  )
)
set "SELF=%~f0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "try { $c=[IO.File]::ReadAllText($env:SELF); $i=$c.IndexOf([string][char]10+'#PS_START'); if($i -lt 0){throw 'PS marker not found'}; IEX $c.Substring($i) } catch { Write-Host ('Setup error: ' + $_.Exception.Message) -ForegroundColor Red; exit 1 }"
exit /b %ERRORLEVEL%
#PS_START
$ErrorActionPreference = 'Stop'
$Variant = 'STANDARD'
$Repo = 'tx-14/Ryvo-Tool'
$BundleDir = Split-Path -Parent $env:SELF

function Pause-Exit([int]$code) {
    Write-Host ''
    Read-Host 'Press Enter to exit' | Out-Null
    exit $code
}
function Step([int]$n, [int]$total, [string]$text) {
    Write-Host ("[{0}/{1}] {2}" -f $n, $total, $text) -ForegroundColor Cyan
}
function Fail([string]$msg, [int]$code = 1) {
    Write-Host ("ERROR: " + $msg) -ForegroundColor Red
    if ($tmpDl -and (Test-Path -LiteralPath $tmpDl)) { Remove-Item -LiteralPath $tmpDl -Recurse -Force -ErrorAction SilentlyContinue }
    Pause-Exit $code
}
function Get-PeMachine([string]$Path) {
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 0x40 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { throw "Not a PE file: $Path" }
    $lfanew = [BitConverter]::ToInt32($bytes, 0x3C)
    if ($lfanew -lt 0 -or $lfanew + 6 -gt $bytes.Length) { throw "Invalid PE header offset in $Path" }
    $machine = [BitConverter]::ToUInt16($bytes, $lfanew + 4)
    if ($machine -eq 0x8664) { return 'x64' }
    if ($machine -eq 0x14C) { return 'x86' }
    return ("unknown(0x{0:X4})" -f $machine)
}
function Get-InstalledVersion([string]$DllPath) {
    if (-not (Test-Path -LiteralPath $DllPath)) { return $null }
    $fv = (Get-Item -LiteralPath $DllPath).VersionInfo.FileVersion
    if (-not $fv) { return $null }
    try { return [version](($fv.Trim()) -replace '[^0-9.].*$', '') } catch { return $null }
}
function Get-AssetName([string]$arch, [string]$tag) {
    $p = "ryvo-tool-$tag-"
    if ($arch -eq 'x86') { return ($p + 'x86-32bit-OpenGL-Standard.zip') }
    switch ($Variant) {
        'DXVK'   { return ($p + 'x64-DirectX-Vulkan-InputNetwork.zip') }
        'STRONG' { return ($p + 'x64-OpenGL-StrongPC-DiscreteGPU.zip') }
        default  { return ($p + 'x64-OpenGL-Standard-Bluestacks5.zip') }
    }
}

Write-Host '============================================================' -ForegroundColor DarkCyan
Write-Host '  Ryvo Tool v1.1.10 Setup' -ForegroundColor White
Write-Host '  Graphics / Input / Network tuning for BlueStacks' -ForegroundColor Gray
Write-Host '============================================================' -ForegroundColor DarkCyan
Write-Host ''

Step 1 5 'Emulator folder'
$emuDir = Read-Host 'Paste your BlueStacks folder path (press Enter for default: C:\Program Files\BlueStacks_msi5)'
if ([string]::IsNullOrWhiteSpace($emuDir)) { $emuDir = 'C:\Program Files\BlueStacks_msi5' }
$emuDir = $emuDir.Trim().Trim('"')
$exePath = Join-Path $emuDir 'HD-Player.exe'
if (-not (Test-Path -LiteralPath $exePath)) {
    Fail "HD-Player.exe not found in: $emuDir"
}
$arch = Get-PeMachine $exePath
Write-Host ("  Found HD-Player.exe ($arch) in $emuDir") -ForegroundColor DarkGray
if ($arch -ne 'x64' -and $arch -ne 'x86') {
    Fail "Unrecognized emulator architecture ($arch). Install the matching package manually instead of this Setup."
}

Step 2 5 'Checking installed version'
$installedDll = Join-Path $emuDir 'dinput8.dll'
$installedVer = Get-InstalledVersion $installedDll
if ($installedVer) { Write-Host ("  Installed Ryvo Tool version: $installedVer") -ForegroundColor DarkGray }
else { Write-Host '  No Ryvo Tool DLL found in the emulator folder.' -ForegroundColor DarkGray }

Step 3 5 'Checking latest release on GitHub'
$latest = $null; $latestVer = $null; $asset = $null; $tag = $null
try {
    $headers = @{ 'User-Agent' = 'RyvoToolSetup'; Accept = 'application/vnd.github+json' }
    $latest = Invoke-RestMethod -Method Get -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers $headers -TimeoutSec 30
    $tag = $latest.tag_name
    $latestVer = [version]($tag.TrimStart('v'))
    $assetName = Get-AssetName $arch $tag
    $asset = $latest.assets | Where-Object { $_.name -eq $assetName } | Select-Object -First 1
    Write-Host ("  Latest release: $tag") -ForegroundColor DarkGray
} catch {
    Write-Host ("  Update check failed (" + $_.Exception.Message + "). Will use the bundled files.") -ForegroundColor Yellow
}

$tmpDl = $null
$sourceDll = $null; $sourceIni = $null; $expectedVer = $null
$doInstall = $true
# Same version number, newer build (e.g. logo refresh): detect by hash so
# this Setup propagates the newest build even when the version is unchanged.
$forceUpdate = $false
$bundleDll = Join-Path $BundleDir 'dinput8.dll'
if ($installedVer -and (Test-Path -LiteralPath $installedDll) -and (Test-Path -LiteralPath $bundleDll)) {
    $ih = (Get-FileHash -LiteralPath $installedDll -Algorithm SHA256).Hash
    $bh = (Get-FileHash -LiteralPath $bundleDll -Algorithm SHA256).Hash
    if ($ih -ne $bh) {
        $forceUpdate = $true
        Write-Host '  A newer build of this version is available (file differs from installed).' -ForegroundColor Yellow
    }
}
if ($installedVer -and $latestVer -and $installedVer -ge $latestVer -and -not $forceUpdate) {
    Write-Host '  Ryvo Tool is already up to date.' -ForegroundColor Green
    $ans = Read-Host 'Reinstall anyway? (y/N)'
    if ($ans -notmatch '^[Yy]') { Pause-Exit 0 }
} elseif ($installedVer -and -not $latestVer) {
    $ans = Read-Host 'Install the bundled version anyway? (y/N)'
    if ($ans -notmatch '^[Yy]') { Pause-Exit 0 }
}

if ($latestVer -and $asset -and (-not $installedVer -or $installedVer -lt $latestVer -or $forceUpdate)) {
    Step 4 5 "Downloading $tag ($arch)..."
    try {
        $tmpDl = Join-Path $env:TEMP ("RyvoToolSetup-" + [guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Force -Path $tmpDl | Out-Null
        $zipPath = Join-Path $tmpDl 'pkg.zip'
        Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zipPath -UseBasicParsing -TimeoutSec 120
        if ($asset.digest) {
            $expectedDigest = ($asset.digest -replace '^sha256:', '').ToUpperInvariant()
            $actualDigest = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash
            if ($actualDigest -ne $expectedDigest) { throw 'Downloaded package SHA-256 mismatch (possible tampering).' }
            Write-Host '  SHA-256 verified.' -ForegroundColor DarkGray
        } else {
            Write-Host '  WARNING: release provides no asset digest; download is unverified.' -ForegroundColor Yellow
        }
        $extract = Join-Path $tmpDl 'pkg'
        Expand-Archive -LiteralPath $zipPath -DestinationPath $extract -Force
        $found = Get-ChildItem -LiteralPath $extract -Recurse -Filter 'dinput8.dll' | Select-Object -First 1
        if (-not $found) { throw 'Downloaded package does not contain dinput8.dll.' }
        $sourceDll = $found.FullName
        $siblingIni = Join-Path $found.DirectoryName 'tx14Graphico.ini'
        if (Test-Path -LiteralPath $siblingIni) { $sourceIni = $siblingIni }
        $expectedVer = $latestVer
        Write-Host '  Download complete.' -ForegroundColor DarkGray
    } catch {
        if ($_.Exception.Message -match 'SHA-256 mismatch') {
            Fail 'Download integrity check failed; refusing to fall back or install anything.'
        }
        Write-Host ("  Download failed (" + $_.Exception.Message + "). Falling back to bundled files.") -ForegroundColor Yellow
        $sourceDll = $null; $sourceIni = $null; $expectedVer = $null
    }
}
if (-not $sourceDll) {
    $sourceDll = Join-Path $BundleDir 'dinput8.dll'
    $bundleIni = Join-Path $BundleDir 'tx14Graphico.ini'
    if (Test-Path -LiteralPath $bundleIni) { $sourceIni = $bundleIni }
    $expectedVer = Get-InstalledVersion $sourceDll
    if (-not $installedVer -or -not $latestVer) {
        Step 4 5 'Installing bundled version...'
    } else {
        Step 4 5 'Updating Ryvo Tool...'
    }
}
if (-not (Test-Path -LiteralPath $sourceDll)) { Fail "Source DLL not found: $sourceDll" }
$srcArch = Get-PeMachine $sourceDll
if ($srcArch -ne $arch) {
    Fail "Architecture mismatch: source DLL is $srcArch but HD-Player.exe is $arch. Refusing to install (would break launch with 0xc000007b)."
}

$running = Get-Process HD-Player -ErrorAction SilentlyContinue
if ($running) {
    $ans = Read-Host 'BlueStacks is running. Close it now so the DLL can be replaced? (y/N)'
    if ($ans -notmatch '^[Yy]') { Fail 'Aborted by user. Close BlueStacks and run Setup again.' 2 }
    $targetProcs = Get-CimInstance Win32_Process -Filter "Name='HD-Player.exe'" | Where-Object { $_.ExecutablePath -eq $exePath }
    if (-not $targetProcs) { Fail 'HD-Player is running from a different folder than the one selected. Close it manually.' 2 }
    $targetProcs | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
    for ($i = 0; $i -lt 20; $i++) {
        if (-not ($targetProcs | Where-Object { Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue })) { break }
        Start-Sleep -Milliseconds 500
    }
    if ($targetProcs | Where-Object { Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue }) { Fail 'BlueStacks (selected folder) is still running. Close it manually and run Setup again.' 2 }
    Write-Host '  BlueStacks closed.' -ForegroundColor DarkGray
}

$stamp = Get-Date -Format 'yyyyMMddHHmmss'
$bk = Join-Path $emuDir "ryvo_backup_$stamp"
New-Item -ItemType Directory -Force -Path $bk | Out-Null
foreach ($n in @('dinput8.dll', 'tx14Graphico.ini', 'XAdyoGraphico.ini')) {
    $p = Join-Path $emuDir $n
    if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination (Join-Path $bk $n) -Force }
}
Write-Host ("  Backup: $bk") -ForegroundColor DarkGray
# Prune older backups: keep the newest 3 in the emulator folder.
Get-ChildItem -LiteralPath $emuDir -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -like 'ryvo_backup_*' -or $_.Name -like 't1haa_backup_*' } |
    Sort-Object LastWriteTime -Descending |
    Select-Object -Skip 3 |
    ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force; Write-Host ("  Pruned old backup: " + $_.Name) -ForegroundColor DarkGray }

$dstDll = Join-Path $emuDir 'dinput8.dll'
try {
    Copy-Item -LiteralPath $sourceDll -Destination $dstDll -Force
    $dstIni = Join-Path $emuDir 'tx14Graphico.ini'
    if (-not (Test-Path -LiteralPath $dstIni)) {
        if ($sourceIni) { Copy-Item -LiteralPath $sourceIni -Destination $dstIni -Force; Write-Host '  Installed default tx14Graphico.ini (none existed).' -ForegroundColor DarkGray }
    } else {
        Write-Host '  Existing tx14Graphico.ini preserved.' -ForegroundColor DarkGray
    }
} catch {
    Write-Host ("  Install failed (" + $_.Exception.Message + ") - restoring backup...") -ForegroundColor Red
    foreach ($n in @('dinput8.dll', 'tx14Graphico.ini', 'XAdyoGraphico.ini')) {
        $b = Join-Path $bk $n; $d = Join-Path $emuDir $n
        if (Test-Path -LiteralPath $b) { Copy-Item -LiteralPath $b -Destination $d -Force }
        elseif ($n -ne 'XAdyoGraphico.ini' -and (Test-Path -LiteralPath $d)) { Remove-Item -LiteralPath $d -Force }
    }
    Fail "Install rolled back from backup in: $bk"
}

$h1 = (Get-FileHash -LiteralPath $sourceDll -Algorithm SHA256).Hash
$h2 = (Get-FileHash -LiteralPath $dstDll -Algorithm SHA256).Hash
if ($h1 -ne $h2) {
    Write-Host '  Hash mismatch after copy - restoring backup...' -ForegroundColor Red
    foreach ($n in @('dinput8.dll', 'tx14Graphico.ini', 'XAdyoGraphico.ini')) {
        $b = Join-Path $bk $n; $d = Join-Path $emuDir $n
        if (Test-Path -LiteralPath $b) { Copy-Item -LiteralPath $b -Destination $d -Force }
        elseif ($n -ne 'XAdyoGraphico.ini' -and (Test-Path -LiteralPath $d)) { Remove-Item -LiteralPath $d -Force }
    }
    Fail "Install rolled back from backup in: $bk"
}
$legacyIni = Join-Path $emuDir 'XAdyoGraphico.ini'
if (Test-Path -LiteralPath $legacyIni) { Remove-Item -LiteralPath $legacyIni -Force }
$finalVer = Get-InstalledVersion $dstDll
if ($expectedVer -and $finalVer) {
    $fvN = [version]::new($finalVer.Major, $finalVer.Minor, $finalVer.Build)
    $evN = [version]::new($expectedVer.Major, $expectedVer.Minor, $expectedVer.Build)
    if ($fvN -ne $evN) {
        Write-Host ("  WARNING: installed version is $finalVer, expected $expectedVer.") -ForegroundColor Yellow
    }
}
if ($tmpDl -and (Test-Path -LiteralPath $tmpDl)) { Remove-Item -LiteralPath $tmpDl -Recurse -Force -ErrorAction SilentlyContinue }

Step 5 5 'Done'
Write-Host ''
Write-Host '============================================================' -ForegroundColor DarkCyan
Write-Host ("  Ryvo Tool " + $finalVer + " installed successfully.") -ForegroundColor Green
Write-Host '  Start BlueStacks to use Ryvo Tool.' -ForegroundColor White
Write-Host '  Log file: XAdyoGraphico.log (next to HD-Player.exe)' -ForegroundColor Gray
Write-Host '============================================================' -ForegroundColor DarkCyan
Pause-Exit 0

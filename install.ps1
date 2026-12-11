# Ryvo Tool - smart installer (local use)
# Usage (from the extracted release package folder):
#   powershell -ExecutionPolicy Bypass -File .\install.ps1
#   powershell -ExecutionPolicy Bypass -File .\install.ps1 -EmulatorDir "C:\Program Files\BlueStacks_msi5"
#   powershell -ExecutionPolicy Bypass -File .\install.ps1 -Uninstall
#   powershell -ExecutionPolicy Bypass -File .\install.ps1 -ForceClose
param(
    [string]$PackageDir = $PSScriptRoot,
    [string]$EmulatorDir = 'C:\Program Files\BlueStacks_msi5',
    [switch]$Uninstall,
    [switch]$ForceClose
)
$ErrorActionPreference = 'Stop'

function Get-PeMachine([string]$Path) {
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 0x40 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { throw "Not a PE file: $Path" }
    $lfanew = [BitConverter]::ToInt32($bytes, 0x3C)
    if ($lfanew -lt 0 -or $lfanew + 6 -gt $bytes.Length) { throw "Invalid PE header offset in $Path" }
    if ($bytes[$lfanew] -ne 0x50 -or $bytes[$lfanew + 1] -ne 0x45 -or $bytes[$lfanew + 2] -ne 0x00 -or $bytes[$lfanew + 3] -ne 0x00) { throw "Invalid PE signature in $Path" }
    $machine = [BitConverter]::ToUInt16($bytes, $lfanew + 4)
    return @{ Machine = $machine; Arch = $(if ($machine -eq 0x8664) { 'x64' } elseif ($machine -eq 0x14C) { 'x86' } else { "unknown(0x$($machine.ToString('X4')))" }) }
}

$exe = Join-Path $EmulatorDir 'HD-Player.exe'
if (-not (Test-Path -LiteralPath $exe)) { throw "HD-Player.exe not found in $EmulatorDir (use -EmulatorDir)" }

$running = Get-Process HD-Player -ErrorAction SilentlyContinue
if ($running) {
    if ($ForceClose) {
        $running | Stop-Process -Force
        Start-Sleep -Seconds 4
        'Closed HD-Player (ForceClose).'
    } else {
        throw 'BlueStacks (HD-Player) is running. Close it first, or re-run with -ForceClose.'
    }
}

if ($Uninstall) {
    $backups = Get-ChildItem -LiteralPath $EmulatorDir -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -like 'ryvo_backup_*' -or $_.Name -like 't1haa_backup_*' } | Sort-Object LastWriteTime -Descending
    if ($backups) {
        $latest = $backups[0].FullName
        foreach ($n in @('dinput8.dll', 'tx14Graphico.ini')) {
            $src = Join-Path $latest $n
            if (Test-Path -LiteralPath $src) {
                if ($n -eq 'dinput8.dll') {
                    $bInfo = Get-PeMachine $src
                    $eInfo = Get-PeMachine $exe
                    if ($bInfo.Machine -ne $eInfo.Machine) { throw "Backup DLL architecture $($bInfo.Arch) does not match HD-Player.exe $($eInfo.Arch); refusing to restore from $latest" }
                }
                Copy-Item -LiteralPath $src -Destination (Join-Path $EmulatorDir $n) -Force; "restored $n"
            }
            elseif (Test-Path -LiteralPath (Join-Path $EmulatorDir $n)) { Remove-Item -LiteralPath (Join-Path $EmulatorDir $n) -Force; "removed $n (no backup copy)" }
        }
        'Uninstall complete: backup restored from ' + $latest
    } else {
        foreach ($n in @('dinput8.dll', 'tx14Graphico.ini')) {
            $p = Join-Path $EmulatorDir $n
            if (-not (Test-Path -LiteralPath $p)) { continue }
            $ours = $false
            try {
                if ($n -eq 'dinput8.dll') {
                    $ours = ([System.Diagnostics.FileVersionInfo]::GetVersionInfo($p).CompanyName -eq 'tx14')
                } else {
                    $ours = ((Get-Content -LiteralPath $p -TotalCount 5 -ErrorAction Stop) -match 'Ryvo Tool')
                }
            } catch { $ours = $false }
            if ($ours) { Remove-Item -LiteralPath $p -Force; "removed $n" }
            else { "left $n in place (not recognized as Ryvo Tool; no backup to restore)" }
        }
        'Uninstall complete: mod files removed where recognized (no backup found).'
    }
    return
}

$dllSrc = Join-Path $PackageDir 'dinput8.dll'
$iniSrc = Join-Path $PackageDir 'tx14Graphico.ini'
if (-not (Test-Path -LiteralPath $dllSrc)) { throw "dinput8.dll not found in package dir $PackageDir" }
if (-not (Test-Path -LiteralPath $iniSrc)) { throw "tx14Graphico.ini not found in package dir $PackageDir" }

$exeInfo = Get-PeMachine $exe
$dllInfo = Get-PeMachine $dllSrc
"HD-Player.exe arch=$($exeInfo.Arch)  package DLL arch=$($dllInfo.Arch)"
if ($exeInfo.Machine -ne $dllInfo.Machine) {
    throw "Architecture mismatch: exe is $($exeInfo.Arch) but DLL is $($dllInfo.Arch). Download the matching release zip (x64 -> ryvo-tool-v1.1.10-x64-OpenGL-Standard-Bluestacks5.zip, x86 -> ryvo-tool-v1.1.10-x86-32bit-OpenGL-Standard.zip). Wrong architecture breaks launch with 0xc000007b."
}

$stamp = Get-Date -Format 'yyyyMMddHHmmss'
$bk = Join-Path $EmulatorDir "ryvo_backup_$stamp"
New-Item -ItemType Directory -Force -Path $bk | Out-Null
foreach ($n in @('dinput8.dll', 'tx14Graphico.ini', 'XAdyoGraphico.ini')) {
    $p = Join-Path $EmulatorDir $n
    if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination (Join-Path $bk $n) -Force }
}
"backup: $bk"
# Prune older backups: keep the newest 3 so the emulator folder does not accumulate ryvo_backup_* dirs forever.
Get-ChildItem -LiteralPath $EmulatorDir -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -like 'ryvo_backup_*' -or $_.Name -like 't1haa_backup_*' } |
    Sort-Object LastWriteTime -Descending |
    Select-Object -Skip 3 |
    ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force; "pruned old backup: $($_.Name)" }

$dllDst = Join-Path $EmulatorDir 'dinput8.dll'
$iniDst = Join-Path $EmulatorDir 'tx14Graphico.ini'
try {
    Copy-Item -LiteralPath $dllSrc -Destination $dllDst -Force
    if (-not (Test-Path -LiteralPath $iniDst)) {
        Copy-Item -LiteralPath $iniSrc -Destination $iniDst -Force
        'installed tx14Graphico.ini (first install)'
    } else {
        'preserved existing tx14Graphico.ini; package INI was not overwritten'
    }
} catch {
    foreach ($n in @('dinput8.dll', 'tx14Graphico.ini', 'XAdyoGraphico.ini')) {
        $b = Join-Path $bk $n; $d = Join-Path $EmulatorDir $n
        if (Test-Path -LiteralPath $b) { Copy-Item -LiteralPath $b -Destination $d -Force }
        elseif ($n -ne 'XAdyoGraphico.ini' -and (Test-Path -LiteralPath $d)) { Remove-Item -LiteralPath $d -Force }
    }
    throw "Install failed ($($_.Exception.Message)) - backup restored from $bk"
}
if (Test-Path -LiteralPath (Join-Path $EmulatorDir 'XAdyoGraphico.ini')) {
    Remove-Item -LiteralPath (Join-Path $EmulatorDir 'XAdyoGraphico.ini') -Force
    'removed legacy XAdyoGraphico.ini (superseded by tx14Graphico.ini)'
}

$h1 = (Get-FileHash -LiteralPath $dllSrc -Algorithm SHA256).Hash
$h2 = (Get-FileHash -LiteralPath $dllDst -Algorithm SHA256).Hash
if ($h1 -ne $h2) {
    foreach ($n in @('dinput8.dll', 'tx14Graphico.ini', 'XAdyoGraphico.ini')) {
        $b = Join-Path $bk $n; $d = Join-Path $EmulatorDir $n
        if (Test-Path -LiteralPath $b) { Copy-Item -LiteralPath $b -Destination $d -Force }
        elseif ($n -ne 'XAdyoGraphico.ini' -and (Test-Path -LiteralPath $d)) { Remove-Item -LiteralPath $d -Force }
    }
    throw "Hash mismatch after copy (source $h1 vs installed $h2) - backup restored from $bk";
}

$vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($dllDst)
"installed OK: version=$($vi.FileVersion) product=$($vi.ProductName) company=$($vi.CompanyName) sha256=$h2"
'Start BlueStacks. Log: XAdyoGraphico.log next to HD-Player.exe. Edit tx14Graphico.ini anytime - changes hot-reload.'

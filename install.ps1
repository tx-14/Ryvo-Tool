# T1HAA Graphics Boost - smart installer (local use)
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
    $backups = Get-ChildItem -LiteralPath $EmulatorDir -Directory -Filter 't1haa_backup_*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending
    if ($backups) {
        $latest = $backups[0].FullName
        foreach ($n in @('dinput8.dll', 'tx14Graphico.ini')) {
            $src = Join-Path $latest $n
            if (Test-Path -LiteralPath $src) { Copy-Item -LiteralPath $src -Destination (Join-Path $EmulatorDir $n) -Force; "restored $n" }
            elseif (Test-Path -LiteralPath (Join-Path $EmulatorDir $n)) { Remove-Item -LiteralPath (Join-Path $EmulatorDir $n) -Force; "removed $n (no backup copy)" }
        }
        'Uninstall complete: backup restored from ' + $latest
    } else {
        foreach ($n in @('dinput8.dll', 'tx14Graphico.ini')) {
            $p = Join-Path $EmulatorDir $n
            if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force; "removed $n" }
        }
        'Uninstall complete: mod files removed (no backup found).'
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
    throw "Architecture mismatch: exe is $($exeInfo.Arch) but DLL is $($dllInfo.Arch). Download the matching release zip (x64 -> free_boost-v1.0.0-x64-OpenGL-Standard-Bluestacks5.zip, x86 -> free_boost-v1.0.0-x86-32bit-OpenGL-Standard.zip). Wrong architecture breaks launch with 0xc000007b."
}

$stamp = Get-Date -Format 'yyyyMMddHHmmss'
$bk = Join-Path $EmulatorDir "t1haa_backup_$stamp"
New-Item -ItemType Directory -Force -Path $bk | Out-Null
foreach ($n in @('dinput8.dll', 'tx14Graphico.ini', 'XAdyoGraphico.ini')) {
    $p = Join-Path $EmulatorDir $n
    if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination (Join-Path $bk $n) -Force }
}
"backup: $bk"

$dllDst = Join-Path $EmulatorDir 'dinput8.dll'
$iniDst = Join-Path $EmulatorDir 'tx14Graphico.ini'
Copy-Item -LiteralPath $dllSrc -Destination $dllDst -Force
Copy-Item -LiteralPath $iniSrc -Destination $iniDst -Force
if (Test-Path -LiteralPath (Join-Path $EmulatorDir 'XAdyoGraphico.ini')) {
    Remove-Item -LiteralPath (Join-Path $EmulatorDir 'XAdyoGraphico.ini') -Force
    'removed legacy XAdyoGraphico.ini (superseded by tx14Graphico.ini)'
}

$h1 = (Get-FileHash -LiteralPath $dllSrc -Algorithm SHA256).Hash
$h2 = (Get-FileHash -LiteralPath $dllDst -Algorithm SHA256).Hash
if ($h1 -ne $h2) { throw "Hash mismatch after copy (source $h1 vs installed $h2) - restoring backup"; }

$vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($dllDst)
"installed OK: version=$($vi.FileVersion) product=$($vi.ProductName) company=$($vi.CompanyName) sha256=$h2"
'Start BlueStacks. Log: XAdyoGraphico.log next to HD-Player.exe. Edit tx14Graphico.ini anytime - changes hot-reload.'

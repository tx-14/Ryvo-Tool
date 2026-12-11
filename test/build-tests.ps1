# Builds all test harnesses in this folder with the same toolchain
# resolution as ..\build.ps1 (-ToolchainRoot / $env:RYVO_TOOLCHAIN /
# legacy %TEMP%\opencode layouts). Usage:
#   powershell -ExecutionPolicy Bypass -File .\build-tests.ps1 [-RunPure]
param(
    [string]$ToolchainRoot = $env:RYVO_TOOLCHAIN,
    [switch]$RunPure
)
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $ToolchainRoot) {
    $candidates = @(
        "C:\Users\Administrator\AppData\Local\Temp\opencode\toolchain\w64devkit\w64devkit",
        "C:\Users\Administrator\AppData\Local\Temp\opencode\toolchain\w64devkit",
        (Join-Path $env:TEMP "opencode\toolchain\w64devkit\w64devkit"),
        (Join-Path $env:TEMP "opencode\toolchain\w64devkit")
    )
    foreach ($cand in $candidates) {
        if (Test-Path (Join-Path $cand "bin\g++.exe")) { $ToolchainRoot = $cand; break }
    }
    if (-not $ToolchainRoot) { $ToolchainRoot = $candidates[0] }
}
$gpp = Join-Path $ToolchainRoot "bin\g++.exe"
if (-not (Test-Path $gpp)) { throw "g++ not found: $gpp (pass -ToolchainRoot or set RYVO_TOOLCHAIN)" }
$env:PATH = (Join-Path $ToolchainRoot "bin") + ";" + $env:PATH

$pure = @('inputtest', 'hitverifytest', 'flicktest')
$glTests = @('gltest', 'hvgltest')

foreach ($t in $pure) {
    & $gpp -O2 -std=c++17 (Join-Path $root "$t.cpp") -o (Join-Path $root "$t.exe")
    if ($LASTEXITCODE -ne 0) { throw "g++ failed: $t.cpp" }
    "built $t.exe"
}
foreach ($t in $glTests) {
    & $gpp -O2 -std=c++17 (Join-Path $root "$t.cpp") -o (Join-Path $root "$t.exe") -lopengl32 -luser32 -lgdi32
    if ($LASTEXITCODE -ne 0) { throw "g++ failed: $t.cpp" }
    "built $t.exe"
}

if ($RunPure) {
    foreach ($t in $pure) {
        "--- running $t"
        & (Join-Path $root "$t.exe")
        if ($LASTEXITCODE -ne 0) { throw "$t FAILED (exit $LASTEXITCODE)" }
    }
    "ALL PURE TESTS PASS"
}
Write-Output "TEST BUILD OK"

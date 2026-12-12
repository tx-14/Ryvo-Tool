# Builds the custom HEADLESS variant (no GUI window, no hotkey hooks, no
# flick/hit measurement) into Custom-DeltaFPS\dinput8.dll (x64 only -
# for the owner's BlueStacks 5 Pie64). Same core as build.ps1; gui.cpp is
# replaced by src\headless_stubs.cpp. Toolchain/MinHook resolution matches
# build.ps1 (-ToolchainRoot/-MinHookRoot, RYVO_TOOLCHAIN/RYVO_MINHOOK,
# vendored third_party\minhook).
param(
    [string]$ToolchainRoot = $env:RYVO_TOOLCHAIN,
    [string]$MinHookRoot   = $env:RYVO_MINHOOK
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
        if (Test-Path (Join-Path $cand "bin\gcc.exe")) { $ToolchainRoot = $cand; break }
    }
    if (-not $ToolchainRoot) { $ToolchainRoot = $candidates[0] }
}
if (-not $MinHookRoot) {
    $vendored = Join-Path $root "third_party\minhook"
    if (Test-Path (Join-Path $vendored "include\MinHook.h")) { $MinHookRoot = $vendored }
    else { $MinHookRoot = "C:\Users\Administrator\AppData\Local\Temp\opencode\toolchain\minhook\minhook-master" }
}
$tc   = $ToolchainRoot
$mh   = $MinHookRoot
$gcc  = Join-Path $tc "bin\gcc.exe"
$gpp  = Join-Path $tc "bin\g++.exe"
$windres = Join-Path $tc "bin\windres.exe"
foreach ($req in @($gcc, $gpp, $windres, (Join-Path $mh "include\MinHook.h"), (Join-Path $mh "src\hook.c"))) {
    if (-not (Test-Path $req)) {
        throw "Missing build prerequisite: $req`nInstall w64devkit (https://github.com/skeeto/w64devkit) and pass -ToolchainRoot or set RYVO_TOOLCHAIN."
    }
}
$env:PATH = (Join-Path $tc "bin") + ";" + $env:PATH

$b = Join-Path $root "build-headless"
New-Item -ItemType Directory -Force -Path $b | Out-Null

$objs = @()
$c_sources = @(
    (Join-Path $mh "src\buffer.c"),
    (Join-Path $mh "src\hook.c"),
    (Join-Path $mh "src\trampoline.c"),
    (Join-Path $mh "src\hde\hde64.c"),
    (Join-Path $mh "src\hde\hde32.c")
)
foreach ($src in $c_sources) {
    $o = Join-Path $b ((Split-Path $src -Leaf) -replace '\.c$', '.o')
    & $gcc -O2 -c "-I$($mh)\include" "-I$($mh)\src" "-I$($mh)\src\hde" $src -o $o
    if ($LASTEXITCODE -ne 0) { throw "gcc failed: $src" }
    $objs += $o
}

$main_o = Join-Path $b "main.o"
& $gpp -O2 -c -std=c++17 "-I$($mh)\include" (Join-Path $root "src\main.cpp") -o $main_o
if ($LASTEXITCODE -ne 0) { throw "g++ failed: main.cpp" }
$objs += $main_o

$stubs_o = Join-Path $b "headless_stubs.o"
& $gpp -O2 -c -std=c++17 (Join-Path $root "src\headless_stubs.cpp") -o $stubs_o
if ($LASTEXITCODE -ne 0) { throw "g++ failed: headless_stubs.cpp" }
$objs += $stubs_o

$ver_o = Join-Path $b "version.o"
Push-Location $root
try { & $windres "version.rc" -O coff -o $ver_o } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "windres failed: version.rc" }
$objs += $ver_o

$outDir = Join-Path $root "Custom-DeltaFPS"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$out = Join-Path $outDir "dinput8.dll"
& $gpp -shared -o $out @objs (Join-Path $root "exports.def") `
    -lopengl32 -luser32 -lgdi32 -lws2_32 -lwinmm -lcomctl32 -lshell32 -lmsimg32 -lole32 -luuid -static-libgcc -static-libstdc++ "-Wl,-s"
if ($LASTEXITCODE -ne 0) { throw "link failed (headless)" }

Get-Item $out | Select-Object FullName, Length
Write-Output "BUILD HEADLESS OK (no GUI)"

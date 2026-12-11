# Builds the 32-bit (x86) variant of Ryvo Tool v1.1.10 (dinput8.dll)
# Output: build32\dinput8.dll  (for 32-bit apps / 32-bit BlueStacks ONLY)
# Toolchain/MinHook resolution matches build.ps1 (-ToolchainRoot/-MinHookRoot
# params, RYVO_TOOLCHAIN/RYVO_MINHOOK env vars, vendored third_party\minhook).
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
        if (Test-Path (Join-Path $cand "bin\i686-w64-mingw32-gcc.exe")) { $ToolchainRoot = $cand; break }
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
$gcc  = Join-Path $tc "bin\i686-w64-mingw32-gcc.exe"
$gpp  = Join-Path $tc "bin\i686-w64-mingw32-g++.exe"
$windres = Join-Path $tc "bin\i686-w64-mingw32-windres.exe"
foreach ($req in @($gcc, $gpp, $windres, (Join-Path $mh "include\MinHook.h"), (Join-Path $mh "src\hook.c"))) {
    if (-not (Test-Path $req)) {
        throw "Missing build prerequisite: $req`nInstall w64devkit (https://github.com/skeeto/w64devkit) and pass -ToolchainRoot or set RYVO_TOOLCHAIN. MinHook is vendored under third_party\minhook (or pass -MinHookRoot / RYVO_MINHOOK)."
    }
}
# windres shells out to i686-w64-mingw32-gcc for preprocessing: needs PATH
$env:PATH = (Join-Path $tc "bin") + ";" + $env:PATH

$b = Join-Path $root "build32"
New-Item -ItemType Directory -Force -Path $b | Out-Null

$objs = @()

$c_sources = @(
    (Join-Path $mh "src\buffer.c"),
    (Join-Path $mh "src\hook.c"),
    (Join-Path $mh "src\trampoline.c"),
    (Join-Path $mh "src\hde\hde32.c")
)
foreach ($src in $c_sources) {
    $o = Join-Path $b ((Split-Path $src -Leaf) -replace '\.c$', '.o')
    & $gcc -O2 -c "-I$($mh)\include" "-I$($mh)\src" "-I$($mh)\src\hde" $src -o $o
    if ($LASTEXITCODE -ne 0) { throw "gcc failed: $src" }
    $objs += $o
}

$main_o = Join-Path $b "main32.o"
& $gpp -O2 -c -std=c++17 "-I$($mh)\include" (Join-Path $root "src\main.cpp") -o $main_o
if ($LASTEXITCODE -ne 0) { throw "g++ failed: main.cpp" }
$objs += $main_o

$gui_o = Join-Path $b "gui32.o"
& $gpp -O2 -c -std=c++17 (Join-Path $root "src\gui.cpp") -o $gui_o
if ($LASTEXITCODE -ne 0) { throw "g++ failed: gui.cpp" }
$objs += $gui_o

$ver_o = Join-Path $b "version32.o"
Push-Location $root
try { & $windres "version.rc" -O coff -o $ver_o } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "windres failed: version.rc" }
$objs += $ver_o

$out = Join-Path $b "dinput8.dll"
& $gpp -shared -o $out @objs (Join-Path $root "exports.def") `
    -lopengl32 -luser32 -lgdi32 -lws2_32 -lwinmm -lcomctl32 -lshell32 -lmsimg32 -lole32 -luuid -static-libgcc -static-libstdc++ "-Wl,-s"
if ($LASTEXITCODE -ne 0) { throw "link failed (x86)" }

Get-Item $out | Select-Object FullName, Length
Write-Output "BUILD X86 OK"

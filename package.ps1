# Packages the four Ryvo Tool release zips from ONE Setup template and the
# current builds. Stages go to release\stage<version-digits>_*; zips to
# release\ryvo-tool-v<Version>-*.zip. Verifies each DLL's embedded version
# before packaging so a stale binary can never be zipped silently.
# Usage: powershell -ExecutionPolicy Bypass -File .\package.ps1 [-Version 1.1.10]
param(
    [string]$Version = '1.1.10',
    [string]$SetupTemplate = $null
)
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$relDir = Join-Path $root 'release'

if (-not $SetupTemplate) {
    $cand = Get-ChildItem -LiteralPath $root -Filter 'Ryvo Tool v* Setup.bat' | Select-Object -First 1
    if (-not $cand) { throw "Setup template not found in $root (Ryvo Tool v* Setup.bat)" }
    $SetupTemplate = $cand.FullName
}
$setupText = [IO.File]::ReadAllText($SetupTemplate)

function Assert-DllVersion([string]$path, [string]$ver) {
    if (-not (Test-Path -LiteralPath $path)) { throw "DLL not found: $path (build first)" }
    $fv = (Get-Item -LiteralPath $path).VersionInfo.FileVersion
    if ($fv -notlike "$ver*") { throw "DLL version mismatch: $path is $fv, expected $ver* - refusing to package" }
}

$packages = @(
    @{ Name = 'std';    Suffix = 'x64-OpenGL-Standard-Bluestacks5';        Dll = (Join-Path $root 'dinput8.dll');            Ini = (Join-Path $root 'tx14Graphico.ini');                          Variant = 'STANDARD'; Extra = $null },
    @{ Name = 'strong'; Suffix = 'x64-OpenGL-StrongPC-DiscreteGPU';        Dll = (Join-Path $root 'dinput8.dll');            Ini = (Join-Path $root 'variants\strong-pc\tx14Graphico.ini');       Variant = 'STRONG';   Extra = (Join-Path $root 'variants\README-STRONG.txt') },
    @{ Name = 'dxvk';   Suffix = 'x64-DirectX-Vulkan-InputNetwork';        Dll = (Join-Path $root 'dinput8.dll');            Ini = (Join-Path $root 'tx14Graphico.ini');                          Variant = 'DXVK';     Extra = (Join-Path $root 'variants\README-DXVK.txt') },
    @{ Name = 'x86';    Suffix = 'x86-32bit-OpenGL-Standard';              Dll = (Join-Path $root 'build32\dinput8.dll');    Ini = (Join-Path $root 'tx14Graphico.ini');                          Variant = 'STANDARD'; Extra = (Join-Path $root 'variants\README-32BIT.txt') }
)

foreach ($pkg in $packages) {
    Assert-DllVersion $pkg.Dll $Version
    if (-not (Test-Path -LiteralPath $pkg.Ini)) { throw "INI not found: $($pkg.Ini)" }
    $stage = Join-Path $relDir ("stage" + ($Version -replace '\.', '') + "_" + $pkg.Name)
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $stage | Out-Null

    Copy-Item -LiteralPath $pkg.Dll -Destination (Join-Path $stage 'dinput8.dll') -Force
    Copy-Item -LiteralPath $pkg.Ini -Destination (Join-Path $stage 'tx14Graphico.ini') -Force
    foreach ($f in @('install.ps1', 'LICENSE', 'README.md', 'README-AR.md')) {
        Copy-Item -LiteralPath (Join-Path $root $f) -Destination $stage -Force
    }
    if ($pkg.Extra) { Copy-Item -LiteralPath $pkg.Extra -Destination $stage -Force }

    $variantSetup = [regex]::Replace($setupText, "\`$Variant\s*=\s*'[^']*'", [System.Text.RegularExpressions.MatchEvaluator]{ param($m) "`$Variant = '$($pkg.Variant)'" })
    if ($variantSetup -notmatch [regex]::Escape("`$Variant = '$($pkg.Variant)'")) { throw "Variant substitution failed for $($pkg.Name)" }
    [IO.File]::WriteAllText((Join-Path $stage "Ryvo Tool v$Version Setup.bat"), $variantSetup)

    $zip = Join-Path $relDir ("ryvo-tool-v{0}-{1}.zip" -f $Version, $pkg.Suffix)
    if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -Force
    $h = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
    "packed $($pkg.Name): $zip sha256=$h"
}
Write-Output 'PACKAGE OK'

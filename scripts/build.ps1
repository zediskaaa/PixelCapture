# Builds PixelCapture into build\<config>\bin.
param([ValidateSet('debug', 'release')][string]$Config = 'release', [switch]$Test, [switch]$Clean)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
. "$PSScriptRoot\env.ps1"
Push-Location $root
try {
    $build = "$root\build\$Config"
    if ($Clean -and (Test-Path $build)) { Remove-Item -Recurse -Force $build }
    if (-not (Test-Path "$build\build.ninja")) {
        cmake --preset $Config
        if ($LASTEXITCODE -ne 0) { throw 'Configuration failed' }
    }
    cmake --build --preset $Config
    if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
    if ($Test) {
        ctest --preset $Config -j 4
        if ($LASTEXITCODE -ne 0) { throw 'Tests failed' }
    }
    Write-Host "Built $build\bin\PixelCapture.exe"
} finally { Pop-Location }

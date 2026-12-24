# Records a test pattern from the real screen and checks the files. Takes about two minutes.
# Leave the top left corner of the main display free. The sync test plays short beeps and
# the volume test a quiet tone.
#   -EnduranceSeconds 3600 -EnduranceFps 120   adds a long run that watches memory use
param([int]$EnduranceSeconds = 30, [int]$EnduranceFps = 60)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build\release\bin\live_tests.exe"
if (-not (Test-Path $exe)) { throw 'Run scripts\build.ps1 first.' }
$failed = @()
Push-Location $root
try {
    # One after another: they share the screen, and parallel runs would disturb the timing.
    foreach ($run in @('capture'), @('quality'), @('pacing'), @('sync', '12'), @('volume'), @('lowdisk'), @('endurance', "$EnduranceSeconds", "$EnduranceFps")) {
        Write-Host "`n== $($run -join ' ')"
        & $exe @run
        if ($LASTEXITCODE -ne 0) { $failed += $run[0] }
    }
} finally { Pop-Location }
if ($failed) { throw "Failed: $($failed -join ', ')" }
Write-Host "`nAll live tests passed."

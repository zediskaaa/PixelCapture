# Loads the MSVC build environment and bundled CMake/Ninja into the current PowerShell session.
$ErrorActionPreference = 'Stop'
if (-not $env:VCPKG_ROOT -or -not (Test-Path "$env:VCPKG_ROOT\vcpkg.exe")) { $env:VCPKG_ROOT = 'C:\vcpkg' }
$pixelCaptureVcpkg = $env:VCPKG_ROOT
$env:PATH += ";${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"  # vcvars looks for vswhere here
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { throw 'Visual Studio Build Tools 2022 are not installed. Run scripts\setup.ps1 first.' }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'The MSVC x64 toolset is not installed. Run scripts\setup.ps1 first.' }
    cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
    }
    $env:PATH = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;$env:PATH"
}
# vcvars points VCPKG_ROOT at Visual Studio's own copy when that component is installed.
$env:VCPKG_ROOT = $pixelCaptureVcpkg

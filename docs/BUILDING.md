# Building and packaging

## Requirements

- Windows 10 or 11, 64-bit, about 20 GB of free disk space
- Visual Studio Build Tools 2022 with the C++ workload and a Windows 10/11 SDK
- Git
- Inno Setup 6 (for the installer only)

`scripts\setup.ps1 -InstallTools` installs whatever is missing through winget. Without the switch, the script only reports missing tools.

## Steps

```powershell
scripts\setup.ps1          # vcpkg, Qt and FFmpeg; 15 to 60 minutes the first time
scripts\build.ps1          # build\release\bin\PixelCapture.exe
scripts\build.ps1 -Test    # also runs the unit tests
scripts\package.ps1        # dist\PixelCapture (portable) and dist\PixelCapture-1.2.3-setup.exe
```

If PowerShell blocks the scripts, start them with `powershell -ExecutionPolicy Bypass -File scripts\build.ps1`.

vcpkg is expected in `C:\vcpkg`. Set `VCPKG_ROOT` to use another folder.

## Visual Studio Code

Open the folder and accept the recommended extensions. **Terminal > Run Build Task** builds the release, **F5** builds and starts the debug version. The other steps above are available as tasks too. IntelliSense reads `compile_commands.json`, which exists after the first build.

## Debug and release

Dependencies are built in release mode only, which saves about half of the build time and disk space. The debug configuration turns off optimization and adds symbols for PixelCapture's own code, but uses the release C++ runtime so that it can link the same libraries.

## Changing the version

Change it in `CMakeLists.txt` and `vcpkg.json`. The installer reads it from `vcpkg.json`.

## Project layout

| Path | Content |
| --- | --- |
| `src/core` | Recording engine, no Qt |
| `src/shaders` | Direct3D shaders for scaling, color conversion and overlays |
| `src/app` | Desktop interface |
| `src/camera` | Virtual camera that other programs load, 64-bit and 32-bit |
| `src/cli` | `pixelcapture-cli`, the same engine for scripts and tests |
| `tests` | Unit tests and live recording tests |
| `scripts`, `installer` | Setup, build and packaging |

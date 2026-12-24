# Third-party software

PixelCapture is distributed under the GNU General Public License, version 3 or later, because it ships with x264 and x265, which are GPL libraries. All libraries are linked dynamically and are built from unmodified vcpkg ports.

| Component | Used for | License |
| --- | --- | --- |
| Qt 6 (qtbase) | Desktop interface | LGPL-3.0 (also GPL) |
| FFmpeg | Encoding, muxing, decoding, audio filters | GPL-2.0-or-later in this configuration |
| x264 | H.264 on the CPU | GPL-2.0-or-later |
| x265 | HEVC on the CPU | GPL-2.0-or-later |
| SVT-AV1 | AV1 on the CPU | BSD-3-Clause-Clear, AOM patent license |
| dav1d | AV1 decoding for thumbnails and checks | BSD-2-Clause |
| oneVPL (libvpl) | Intel Quick Sync | MIT |
| AMD AMF headers | AMD encoder interface | MIT |
| ffnvcodec headers | NVIDIA encoder interface | MIT |
| zlib, bzip2, brotli, libpng, libjpeg-turbo, FreeType, HarfBuzz, PCRE2, double-conversion, md4c | Dependencies of Qt and FFmpeg | Permissive licenses |
| Microsoft Visual C++ runtime | C++ runtime | Microsoft redistributable terms |

The installer puts the complete license texts into the `licenses` folder.

## Source code of the libraries

The exact versions and build recipes are fixed by the `builtin-baseline` commit in `vcpkg.json`. `scripts/setup.ps1` downloads those sources and builds the same binaries. After it has run, the original source archives are in `%VCPKG_ROOT%\downloads`.

## Patents

H.264 and HEVC may be covered by patents in some countries. AV1 and FFV1 are available as royalty-free alternatives.

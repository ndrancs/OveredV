# Third-Party Notices & Attributions

This repository contains only original port glue, launcher/input/HUD code, build
scripts, documentation, and runtime patches. It does **not** include any
copyrighted game code, game assets, encryption keys, or Sony PlayStation 3
firmware.

## Embedded Third-Party Data

### Fira Sans (SIL Open Font License 1.1)
- **Used in:** `port/acv_font.h` (pre-baked `32x32` signed-distance-field glyph
  atlas used by the Setup Wizard, in-window D3D12 launcher, `ESC` / `L3+R3` HUD
  overlay, and procedural KB+M / Xbox / Steam Deck button prompts).
- **Upstream:** Fira Sans by Carrois Apostrophe / Mozilla (`FiraSans-Medium`).
- **Copyright:** Digitized data copyright 2012-2018: The Mozilla Foundation,
  Telefonica S.A., Carrois Corporate GbR and bBox Type GmbH.
- **License:** SIL Open Font License, Version 1.1 (`OFL-1.1`). No Reserved Font
  Names are claimed by this project; the embedded SDF tables are used strictly
  as UI typography within the compiled executables.

### Natural Earth 110m Cultural & Physical Vector Data (Public Domain)
- **Used in:** `port/acv_tactical_map.cpp` (simplified `110m` world coastline
  polygons rendered in the pre-boot live Pilot Map).
- **Upstream:** Natural Earth (`https://www.naturalearthdata.com/`).
- **License:** Public Domain (CC0 equivalent).

### stb_truetype v1.26 (MIT OR Public Domain / Unlicense)
- **Used in:** `port/stb_truetype.h` & `port/acv_cjk_font.cpp` (on-demand CJK &
  extended-Unicode glyph rasterizer on Linux / SteamOS and custom font files).
- **Upstream:** `stb` by Sean Barrett (`https://github.com/nothings/stb`).
- **License:** Dual MIT License OR Public Domain (Unlicense).

### Community Localization & Contributions
- **Simplified Chinese (`zh-CN`) UI Localization & Dynamic CJK Atlas Prototype:**
  Contributed by `@killstar5555` (`OveredV#29`), adapted into `port/acv_i18n_table.inc`,
  `port/acv_i18n.{h,cpp}`, and `port/acv_cjk_font.{h,cpp}` under the repository license.

<details>
<summary>SIL Open Font License Version 1.1 (Full Text)</summary>

```text
Digitized data copyright 2012-2018: The Mozilla Foundation, Telefonica S.A., Carrois Corporate GbR and bBox Type GmbH.

This Font Software is licensed under the SIL Open Font License, Version 1.1.
This license is copied below, and is also available with a FAQ at:
http://scripts.sil.org/OFL

-----------------------------------------------------------
SIL OPEN FONT LICENSE Version 1.1 - 26 February 2007
-----------------------------------------------------------

PREAMBLE
The goals of the Open Font License (OFL) are to stimulate worldwide
development of collaborative font projects, to support the font creation
efforts of academic and linguistic communities, and to provide a free and
open framework in which fonts may be shared and improved in partnership
with others.

The OFL allows the licensed fonts to be used, studied, modified and
redistributed freely as long as they are not sold by themselves. The
fonts, including any derivative works, can be bundled, embedded,
redistributed and/or sold with any software provided that any reserved
names are not used by derivative works. The fonts and derivatives,
however, cannot be released under any other type of license. The
requirement for fonts to remain under this license does not apply
to any document created using the fonts or their derivatives.

DEFINITIONS
"Font Software" refers to the set of files released by the Copyright
Holder(s) under this license and clearly marked as such. This may
include source files, build scripts and documentation.

"Reserved Font Name" refers to any names specified as such after the
copyright statement(s).

"Original Version" refers to the collection of Font Software components as
distributed by the Copyright Holder(s).

"Modified Version" refers to any derivative made by adding to, deleting,
or substituting -- in part or in whole -- any of the components of the
Original Version, by changing formats or by porting the Font Software to a
new environment.

"Author" refers to any designer, engineer, programmer, technical
writer or other person who contributed to the Font Software.

PERMISSION & CONDITIONS
Permission is hereby granted, free of charge, to any person obtaining
a copy of the Font Software, to use, study, copy, merge, embed, modify,
redistribute, and sell modified and unmodified copies of the Font
Software, subject to the following conditions:

1) Neither the Font Software nor any of its individual components,
in Original or Modified Versions, may be sold by itself.

2) Original or Modified Versions of the Font Software may be bundled,
redistributed and/or sold with any software, provided that each copy
contains the above copyright notice and this license. These can be
included either as stand-alone text files, human-readable headers or
in the appropriate machine-readable metadata fields within text or
binary files as long as those fields can be easily viewed by the user.

3) No Modified Version of the Font Software may use the Reserved Font
Name(s) unless explicit written permission is granted by the corresponding
Copyright Holder. This restriction only applies to the primary font name as
presented to the users.

4) The name(s) of the Copyright Holder(s) or the Author(s) of the Font
Software shall not be used to promote, endorse or advertise any
Modified Version, except to acknowledge the contribution(s) of the
Copyright Holder(s) and the Author(s) or with their explicit written
permission.

5) The Font Software, modified or unmodified, in part or in whole,
must be distributed entirely under this license, and must not be
distributed under any other license. The requirement for fonts to
remain under this license does not apply to any document created
using the Font Software.

TERMINATION
This license becomes null and void if any of the above conditions are
not met.

DISCLAIMER
THE FONT SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO ANY WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT
OF COPYRIGHT, PATENT, TRADEMARK, OR OTHER RIGHT. IN NO EVENT SHALL THE
COPYRIGHT HOLDER BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
INCLUDING ANY GENERAL, SPECIAL, INDIRECT, INCIDENTAL, OR CONSEQUENTIAL
DAMAGES, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE FONT SOFTWARE.
```

</details>

## External Runtime & Vendored Components (Built via `ps3recomp`)

### ps3recomp (MIT License)
- **Upstream:** <https://github.com/sp00nznet/ps3recomp>
- **Copyright:** Copyright (c) 2026 Ned Heller / sp00nznet
- **License:** MIT License.
- **Usage:** Checked out separately at pinned commit
  `9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` and patched locally via
  `scripts/apply_patches.sh`.

### Components Compiled Into `OveredV` / `OveredV-Host.exe` via `ps3recomp`
- **at3_standalone (ATRAC3 / ATRAC3+ decoders from FFmpeg via PPSSPP):**
  **LGPL-2.1-or-later**. Statically linked into the host executable from
  `ps3recomp/third_party/at3_standalone` (unmodified PPSSPP `ext/at3_standalone`
  commit `ebc151f8f28beca7c07c9ec5d183fc6171c4a1fc`). Complete source code and
  CMake build scripts for OveredV and `ps3recomp` are publicly available so
  users may modify `at3_standalone` and rebuild/relink the host executable under
  LGPL-2.1 Section 6. Full license text is bundled in
  `licenses/at3_standalone/COPYING.LGPLv2.1`.
- **Mbed TLS 3.6.7:** Dual **Apache-2.0 OR GPL-2.0-or-later** (taken under
  Apache-2.0; <https://github.com/Mbed-TLS/mbedtls>). Used for TLS/SSL HLE.
- **Monocypher 4.0.3:** Dual **BSD-2-Clause OR CC0-1.0**
  (<https://monocypher.org>). Used for Ed25519 signing in network HLE.
- **SMAA (Subpixel Morphological Antialiasing):** **MIT License**
  (Copyright (C) 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando
  Navarro, Diego Gutierrez). Used for optional post-processing AA.
- **volk (Linux Vulkan entry-point loader):** **MIT License**
  (Copyright (c) 2018-2026 Arseny Kapoulkine;
  <https://github.com/zeux/volk>).

### Soulbrandt (Reference Architecture)
- **Upstream:** <https://github.com/JonathanDC64/Soulbrandt>
- **Usage:** Architectural reference for PS3 static recompilation workflow,
  portable toolchain packaging, and firmware LLE integration.

## Release-Bundled & On-Demand Open-Source Components

Prebuilt GitHub Releases (`OveredV-x86_64.AppImage` and `OveredV-win64.zip`)
and the Setup Wizard's on-demand toolchain cache (`scripts/toolchain.json`) use
the following unmodified open-source components. Exact corresponding source
archives for the LGPL-2.1 and SDL2 release libraries are mirrored directly on
this repository's
[`third-party-sources`](https://github.com/shameless-vibecoder/OveredV/releases/tag/third-party-sources)
release:

- **FFmpeg 8.1.3** (`libavcodec` + `libavutil`, MPEG-2 video decoder and parser
  only): **LGPL-2.1-or-later**.
  - Same-site source archive:
    <https://github.com/shameless-vibecoder/OveredV/releases/tag/third-party-sources>
    (`ffmpeg-8.1.3.tar.xz`, SHA-256
    `7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3`)
  - Upstream source archive: <https://ffmpeg.org/releases/ffmpeg-8.1.3.tar.xz>
  - Loaded dynamically at runtime; users may replace the shared libraries / DLLs
    with their own ABI-compatible build.
- **vkd3d 2.1** (Linux AppImage D3D12-on-Vulkan runtime): **LGPL-2.1-or-later**.
  - Same-site source archive:
    <https://github.com/shameless-vibecoder/OveredV/releases/tag/third-party-sources>
    (`vkd3d-2.1.tar.xz`, SHA-256
    `7510146aff2adfb4ae07ab890701a607e5ff7c66e57100cfc9f630ec92eeda6a`)
  - Upstream source archive: <https://dl.winehq.org/vkd3d/source/vkd3d-2.1.tar.xz>
  - Linked dynamically as `libvkd3d.so.1` / `libvkd3d-shader.so.1` /
    `libvkd3d-utils.so.1`.
- **SDL2 2.32.8**: **Zlib License** (<https://github.com/libsdl-org/SDL>,
  corresponding source tarball also mirrored on `third-party-sources`).
- **glslang / SPIRV-Tools** (Linux AppImage shader compilation): **Apache-2.0 /
  BSD-3-Clause** (<https://github.com/KhronosGroup/glslang>,
  <https://github.com/KhronosGroup/SPIRV-Tools>).
- **LLVM / Clang + LLD 22.1.8** (on-demand portable compiler downloaded into
  `<data_dir>/tools/llvm` when no local Clang is present):
  **Apache-2.0 WITH LLVM-exception** (<https://github.com/llvm/llvm-project>),
  with minimal **libxml2 2.9.14** (**MIT License**) on Linux.
- **Python 3.13** (on-demand portable runtime downloaded into
  `<data_dir>/tools/python` when no Python >= 3.10 is present):
  **PSF-2.0** (official Windows embeddable package from <https://www.python.org/>;
  Linux standalone package from <https://github.com/astral-sh/python-build-standalone>).

## Trademarks

*Armored Core V* is a registered trademark of FromSoftware, Inc. and Bandai
Namco Entertainment Inc. PlayStation and PS3 are registered trademarks of Sony
Interactive Entertainment Inc. This is an independent, non-commercial
preservation and interoperability project and is not affiliated with or endorsed
by FromSoftware, Bandai Namco, or Sony.

# Xbox 360 (`Xenon` / `Xenos`) vs. PS3 (`BLUS30516` / `BLUS31194`) Asset Format Parity Audit

This document records the clean-room format, endianness, compression, geometry, texture, shader, audio, script, and video differences between user-owned Xbox 360 *Armored Core V* (`TitleID 0x4E4D084F`, `NM-2127`) disc dumps and PlayStation 3 `BLUS30516 v01.03` (*Armored Core V*) / `BLUS31194 v01.02` (*Armored Core: Verdict Day*).

All inspection and extraction workflows are implemented in [`scripts/dev/x360_parity.py`](../scripts/dev/x360_parity.py) (standard-library Python 3, zero copyrighted game bytes or proprietary console keys in the repository) and verified in CI by [`scripts/test_x360_parity.py`](../scripts/test_x360_parity.py).

---

## 1. Executive Summary Matrix

| Subsystem | Xbox 360 (`0x4E4D084F` Xenon / Xenos) | PS3 `BLUS30516` (ACV) / `BLUS31194` (ACVD) | Cross-Platform Reuse / Port Impact |
| :--- | :--- | :--- | :--- |
| **Disc / Top-Level FS** | `XDVDFS` (`MICROSOFT*XBOX*MEDIA`) inside XGD2 (`0x0FD90000` Redump / `0x0FDA0000` trimmed); 26 top-level files | ISO-9660 / Joliet `PS3_GAME/USRDIR/` with `11,989+` loose files across 25 subdirectories | Xbox 360 packs game VFS into `bind/dvdbnd5.bhd` + `bind/dvdbnd.bdt` (`3.30 GB`) and `bind/script.bhd` + `bind/script.bdt` (`1.33 MB`). |
| **Executable** | `default.xex` (`XEX2` -> `ACV.exe`, `PE32` `0x01F2` PowerPC BE, `base=0x82000000`, `entry=0x82B90778`, `image_size=0x01A10000`, `enc=1`, `comp=1` Basic Blocks, XDK `2.0.20871.16384`) | `EBOOT.BIN` (`SCE` SELF -> 64-bit LP32/PPC64 Cell PPU ELF + `libsre.sprx` + `libspurs_jq.sprx` + SPU tasks) | Both guest CPUs are **32-bit Big-Endian PowerPC** (`VMX128` on Xenon vs. `AltiVec` + 6 SPUs on Cell); Xbox 360 links `D3D9`, `XGRAPHC`, `XAUDIO2`, `XNET`, `XONLINE` statically into a single monolithic PE image. |
| **Split Archives** | `BHD5` (`flag=0x00` BE, `2,833` buckets, `19,747` records, `* 37` path hash) + `BHF3`/`BDF3` (`11G21X35`, `445` zlib entries) | Loose `USRDIR/` tree (plus `BND3` `JP100` per-object binders) | `10,056` `dvdbnd5.bhd` hashes map 1:1 to PS3 `USRDIR` paths; remaining `9,691` records flatten sub-binders and Xbox-specific shader/resource paths. |
| **`DCX` Compression** | **`100% DFLT`** (standard RFC 1950 zlib stream) | **`EDGE`** (`EgdT` 64 KB Cell SPU chunked raw-deflate streams) + `DFLT` | Xbox 360 completely eliminates PS3 `EgdT` SPU deflate tables; standard `zlib` inflates every `.dcx` directly. |
| **3D Models (`FLVER2`)** | `FLVER\0` **`'B'` (Big-Endian)**, `ver=0x20009` (ACV); `vidx_sz=16`, `faceset.flags=0x00000000`, **`strip=1` (`uint16_t` `0xFFFF` primitive-restart strips)**, **1 interleaved 32B-stride VB/mesh** | `FLVER\0` **`'B'` (Big-Endian)**, `ver=0x20009` (ACV) / `0x2000F` (ACVD); `vidx_sz=8`, **`faceset.flags=0x40000000` (Sony `EdgeGeom` SPU chunks)**, **3 split VBs/mesh** | **Major simplification on Xbox 360:** zero `EdgeGeom` SPU decompression and zero 256-vertex SPU partition seam duplication (`am0010.flv` shrinks `28%` from `751,616 B` to `542,720 B`). `.mlb` and `SMD4` `.smd` shadow meshes are **100% byte-identical**. |
| **Textures (`TPF\0`)** | `platform=0x01` (**Big-Endian** `TPF` header, **28-byte** entry header), **Xenos macro-tiled + `GPUENDIAN_8IN16` 16-bit byte-swapped** DXT1/DXT5/DXN (`CTX1`) | `platform=0x02` (**Big-Endian** `TPF` header, **32-byte** entry header with `CellGcm` remap), linear/Morton GTF DXT1/DXT5/ARGB8 | Both platforms use Big-Endian `TPF\0` outer headers (`data[12] in (1, 2)`), **not** little-endian. Xbox 360 texel words are 16-bit byte-swapped (`29 25 19 03 aa aa aa aa` vs. PS3 `25 29 03 19 aa aa aa aa`) and padded to Xenos macro-tile pitch/alignment. |
| **Shaders (`BND3`)** | `BND3` (`11K3P50`, `fmt=0x2A` BE) packing XDK Xenos microcode: **`.xvu` (`0x102A1101` VS)** and **`.xpu` (`0x102A1100` PS)** | `BND3` (`07G24R38`, `fmt=0x26` BE) packing RSX `NV47` `CgBinaryProgram` objects: **`.vpo` / `.fpo` (`0xFF0F0011`)** | Completely distinct GPU ISAs: Xenos unified ALU+fetch R500 microcode (`alu`/`vfetch`/`tfetch` + eDRAM exports) vs. RSX `NV47` fixed VP/FP register combiners. |
| **Params, UI & FMG** | Big-Endian `param/*.bin`, `lang/*/*.drb` (`\0BRD`), `lang/*/*.fmg` (UTF-16BE) | Big-Endian `param/*.bin`, `lang/*/*.drb` (`\0BRD`), `lang/*/*.fmg` (UTF-16BE) | **100% SHA-256 byte-identical** across matched `param/*.bin` and `lang/*/*.drb` files (both discs also include dormant `lang/cn/` assets). |
| **Lua Scripts (`.lc`)** | `bind/script.bhd` (`BHF3`) -> 32-bit Big-Endian **Lua 5.0 (`\x1bLuaP`)** (`@N:\ACV\data\game\xbox\...`) | Loose `USRDIR/**/*.lc` -> 32-bit Big-Endian **Lua 5.0 (`\x1bLuaP`)** (`@N:\ACV\data\game\ps3\...`) | Identical 16-byte `\x1bLuaP\x01\x04\x04\x04\x06\x08\x09\x09\x08` VM header and bytecode; differs only by the embedded build-server source string (`\xbox\` vs. `\ps3\`). |
| **Audio (`FEV1`/`FSB4`)** | `sound/*.fev` (`FEV1` LE, **byte-identical** except `acv.fev`) + `sound/*.fsb` (`FSB4` **`FSOUND_XMA` `0x01002020`/`0x01002040` hardware XMA2** with 112B–588B seek headers) | `sound/*.fev` (`FEV1` LE) + `sound/*.fsb` (`FSB4` **`0x00002130` ADPCM** & **`0x10002240` / `0x10002220` Cell MP3**, 80B sample headers) | Xbox 360 runs FMOD Ex over `XAUDIO2` using XMA2 streams (`carol.fsb` is `4.08 MB` XMA2 vs. `22.50 MB` PS3 ADPCM). All `119` `sound/*.fev` + `*.fsb` files reside inside `bind/dvdbnd5` (not a separate disc). |
| **Cutscenes (`movie/`)** | Loose `movie/jp/*.wmv` (`18` files on XDVDFS, Microsoft ASF `30 26 B2 75...` wrapping **VC-1 / WMV9 + WMA**) | Loose `USRDIR/movie/jp/*.pam` (`PAMF0041` wrapping **H.264/AVC + ATRAC3plus**) | Separate container and A/V codecs; neither is packed inside `dvdbnd5`. |

---

## 2. XGD2 Disc Layout & `XEX2` Executable Findings

### 2.1 XGD2 `XDVDFS` Partition Geometry
- Redump dual-layer Xbox 360 XGD2 images (`7,838,695,424` bytes) place the game `XDVDFS` partition at byte offset **`0x0FD90000`** (`265,883,648`), with the 20-byte `MICROSOFT*XBOX*MEDIA` volume descriptor at `0x0FD90000 + 32 * 2048` (`0x0FDA0000`). Trimmed/CloneCD XGD2 images start at `0x0FDA0000`, XGD3 at `0x02080000`, XGD1 at `0x18300000`, and raw partition dumps at `0x00000000`. `XdvdfsImage` in `x360_parity.py` probes all five standard offsets automatically.
- The ACV USA XDVDFS root contains exactly **26 files**:
  - `default.xex` (`23,248,896` B)
  - `bind/dvdbnd5.bhd` (`338,640` B) + `bind/dvdbnd.bdt` (`3,298,094,700` B)
  - `bind/script.bhd` (`18,308` B) + `bind/script.bdt` (`1,328,198` B)
  - `movie/jp/*.wmv` (`18` WMV cutscene/tutorial videos)
  - `NxeArt` (`1,085,440` B) and `$SystemUpdate/*` (`2` system update files)

### 2.2 `default.xex` (`XEX2`) Structure
- **Identity:** `TitleID = 0x4E4D084F` (`NM-2127`), `OriginalPEName = ACV.exe`, `ver = 0x00000001`, `base_ver = 0x00000001`, `disc = 1/1`.
- **Memory Map:** `ImageBase = 0x82000000`, `ImageSize = 0x01A10000` (`27,328,512` B), `EntryPoint = 0x82B90778`, `DefaultStackSize = 0x00100000` (`1 MiB`), `pe_offset = 0x4000`, `security_offset = 0x90`.
- **Compression & Encryption (`0x000003FF`):** `encryption_type = 1` (AES-128-CBC with per-XEX session key at `security_offset + 0x150`) and **`compression_type = 1` (Basic Block Compression — 5 `{data_size, zero_size}` pairs, *not* LZX `comp_type = 2`)**.
- **Dynamic Imports (`0x000103FF`):** Only `xam.xex` and `xboxkrnl.exe`.
- **Static XDK Libraries (`0x000200FF`, November 2011 XDK `2.0.20871.16384`, MSVC `16.0.11886.17408`):** `XAPILIB`, `D3D9`, `D3DX9`, `XGRAPHC`, `XBOXKRNL`, `LIBCPMT`, `XONLINE`, `XNET`, `XMP`, `XAUDIO2`, `XAPOBA`, `XMCORE`, `XMIC`, `XHV2`, `XPARTY`, `LINK`, `C2`, `C1`.
- **Audio VFS Note:** All 119 FMOD `.fev` and `.fsb` banks (`sound/acv_bgm_bgm.fev`, `sound/bgm.fsb`, `sound/carol.fsb`, etc.) are packed inside `bind/dvdbnd5.bhd` + `bind/dvdbnd.bdt`. Early static-recompilation boot failures reporting `NtCreateFile FAILED: dlc_sound:\acv_bgm_bgm.fev` occur when the game probes optional Xbox LIVE DLC voice/music mounts (`dlc_sound:\`) before falling back to its `BHD5` virtual archive mount—or when the `BHD5` VFS binder fails to mount `game:\bind\dvdbnd5.bhd`.

---

## 3. Deep Format Diffs vs. PS3 `BLUS30516` & `BLUS31194`

### 3.1 Geometry (`FLVER2`: Native Xenos Strips vs. PS3 `EdgeGeom`)
Comparing `model/ac/parts/arm/am0010/am0010_m.bnd.dcx` (`am0010.flv`, `FLVER2` `0x20009` on ACV; `0x2000F` on ACVD `BLUS31194`):
- **Shared:** Big-endian `'B'` header, identical bone hierarchy, identical dummy points, identical material/texture stem tables, and **byte-identical** sibling `am0010_m.mlb` (`5,824` B) and `am0010_s.smd` (`24,576` B `SMD4` shadow mesh).
- **Index Buffers (`Faceset`):**
  - **Xbox 360:** `flags = 0x00000000`, `triangle_strip = 1`, `vertex_index_bits = 16`. Indices are raw big-endian `uint16_t` triangle strips terminated by Xenos native `0xFFFF` primitive-restart indices (`0000 0001 0002 ffff 0003 0004 0005 ffff ...`).
  - **PS3 (`BLUS30516` & `BLUS31194`):** `flags = 0x40000000`, `triangle_strip = 0`, `vertex_index_bits = 8`. Indices and vertex batches are compressed into Sony `EdgeGeom` SPU JobQueue packets requiring runtime SPU (or `acv_jq_native`) decompression.
- **Vertex Buffers (`Vb` & `BufferLayout`):**
  - **Xbox 360:** **1 interleaved 32-byte-stride VB per mesh** (`4` meshes -> `4` VBs, `10,273` vertices on mesh 0) containing all 5 attributes in stream 0: `FLOAT3` Position (`+0`), packed 4-byte Normal (`+12`), packed 4-byte Tangent (`+16`), `UBYTE4` Color (`+20`), and `SHORT2` UV (`+24`).
  - **PS3:** **3 split VBs per mesh** (`4` meshes -> `12` VBs, `13,581` vertices on mesh 0 due to `<= 256`-vertex SPU partition seam duplication), isolating 12-byte `FLOAT3` Position in stream 0 so Cell SPUs can DMA positions alone during culling/skinning.

### 3.2 Textures (`TPF\0`: `platform=0x01` Xenos vs. `platform=0x02` RSX)
Comparing `image/authenticate/authenticate00.tpf` (`1024x256` DXT1, 4 mipmaps):
- **Header Endianness Pitfall:** Byte `0x0C` (`platform`) is `0x01` on Xbox 360 and `0x02` on PS3. **Both use Big-Endian (`>`) `uint32` fields** in the outer `TPF\0` header and per-texture entries (unlike PC `0x00` / PS4 `0x04` which are little-endian).
- **Per-Texture Descriptor Width:**
  - **Xbox 360 (`0x01`):** **28 bytes** (`data_offset`, `data_size`, `format`, `type`, `mipmaps`, `flags`, `width`, `height`, `unk0`, `name_offset`, `unk1`).
  - **PS3 (`0x02`):** **32 bytes** (adds a 32-bit `CellGcmTexture` channel-remap word).
- **Texel Tiling & Byte-Order:**
  - **Xbox 360:** Xenos macro-tiled (`32x32`-block aligned -> `0x2E000` B vs. PS3's `0x2AAC8` B) with **`GPUENDIAN_8IN16` 16-bit halfword byte-swapping** on every DXT color endpoint and selector word (`29 25 19 03 aa aa aa aa` vs. PS3 `25 29 03 19 aa aa aa aa`). Normal maps on Xbox 360 additionally use Xenos two-channel `DXN`/`CTX1` (`D3DFMT_CTX1` / `BC5`) requiring tangent-space `Z = sqrt(1 - X^2 - Y^2)` reconstruction.

### 3.3 Shaders (`.xvu`/`.xpu` Xenos Microcode vs. `.vpo`/`.fpo` RSX Cg)
- **Xbox 360:** Packed in `BND3` (`11K3P50`, `format = 0x2A`) containers inside `dvdbnd5` containing XDK compiled shader objects:
  - **`.xvu`** (`0x102A1101`): Xenos Compiled Vertex Shader container (constant table + R500 `vfetch`/ALU microcode words).
  - **`.xpu`** (`0x102A1100`): Xenos Compiled Pixel Shader container (sampler/ALU constants + R500 `tfetch`/ALU/eDRAM export microcode words).
- **PS3 (`BLUS30516` & `BLUS31194`):** Loose `USRDIR/shader/*.bnd` (`07G24R38`, `format = 0x26`) containing `0xFF0F0011` `CgBinaryProgram` RSX `NV47` `.vpo` and `.fpo` microcode binaries.
- **Architectural Implication (cf. Xenia Edge & Milestone 7 `#61`/`#62`):** Bringing up Xbox 360 assets on D3D12/Vulkan bypasses all Cell SPU `EdgeGeom` skinning/culling complexity, at the cost of requiring Xenos `PM4` ring + eDRAM `Resolve` translation, `GPUENDIAN_8IN16` untiling, and R500 `.xvu`/`.xpu` microcode-to-DXIL/SPIR-V translation.

---

## 4. Usage Reference (`scripts/dev/x360_parity.py`)

```bash
# 1. Inspect or extract an Xbox 360 XGD2/XGD3/XDVDFS disc image
python3 scripts/dev/x360_parity.py inspect-iso "/path/to/Armored Core V.iso"
python3 scripts/dev/x360_parity.py extract-iso "/path/to/Armored Core V.iso" -o /tmp/acv_x360 --glob "bind/*"

# 2. Inspect XEX2 headers or unpack to PowerPC PE32 (user-supplied key for enc_type=1; zero keys in repo)
python3 scripts/dev/x360_parity.py inspect-xex /tmp/acv_x360/default.xex --json
python3 scripts/dev/x360_parity.py unpack-xex /tmp/acv_x360/default.xex -o /tmp/ACV.pe --key-hex "$XEX_KEY_HEX"

# 3. Inspect or extract BHD5/BDT & BHF3/BDF3 archives (with PS3 USRDIR path-hash resolution)
python3 scripts/dev/x360_parity.py inspect-bhd /tmp/acv_x360/bind/dvdbnd5.bhd \
  --bdt /tmp/acv_x360/bind/dvdbnd.bdt --ps3-root "/path/to/PS3_GAME/USRDIR"
python3 scripts/dev/x360_parity.py extract-bhd /tmp/acv_x360/bind/script.bhd \
  --bdt /tmp/acv_x360/bind/script.bdt -o /tmp/acv_x360_scripts

# 4. Run automated cross-platform parity comparison against PS3 USRDIR
python3 scripts/dev/x360_parity.py compare \
  --x360 "/path/to/Armored Core V.iso" \
  --ps3 "/path/to/PS3_GAME/USRDIR" --json
```

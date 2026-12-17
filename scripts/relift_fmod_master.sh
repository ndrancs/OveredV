#!/usr/bin/env bash
# Re-lift the FMOD SPURS master image (spu_0003) with a function entry at every call return
# address. FMOD relocates its codec/DSP plugins into local store and calls them; the runtime
# interprets that code and must resume lifted code exactly at the return address, which only
# works when that address is a function entry. Run after build_spu_workloads.py.
set -e
DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$DIR"
python3 ps3recomp/tools/spu_disasm.py work/spu/spu_0003_at_01AA1200.elf > work/spu0003.dis
addrs=$(python3 - <<'PY'
import re
rets=set()
for l in open("work/spu0003.dis"):
    m=re.match(r"^([0-9A-F]{8}):\s+[0-9A-F]{8}\s+(bisl|brsl|brasl|bisled)\b", l, re.I)
    if m: rets.add(int(m.group(1),16) + 0x2F00 + 4)   # file offset -> LS (text at file 0x100 = LS 0x3000), +4 = return
print(",".join("0x%05X"%a for a in sorted(rets)))
PY
)
python3 ps3recomp/tools/build_spu_workloads.py --images work/spu --lifted work/spu-lifted \
    --out work/spu-lifted/spu_workloads.c --register-fn acv_spu_register_all --constructor --title acv \
    --extra-funcs "spu_0003_at_01AA1200=$addrs" --relift
# Re-lift Edge zlib decompressor (spu_0000) with native inflate_ls hook (0x8768).
python3 ps3recomp/tools/spu_lifter.py --auto-functions work/spu/spu_0000_at_01A06C00.elf \
    --symbol-prefix spu_0000_at_01A06C00_ \
    --native-hook 0x8768=spu_hook_inflate_ls \
    -o work/spu-lifted/spu_0000_at_01A06C00
# Re-lift Dantelion2's GCM command dispatcher (spu_0001) with --regions, jump-table
# --bi-switch gotos, and native hooks/blocks for DMA and the command ring hot path.
python3 ps3recomp/tools/spu_lifter.py --auto-functions work/spu/spu_0001_at_01A20380.elf --regions \
    --symbol-prefix spu_0001_at_01A20380_ \
    --bi-switch 0x5548=0x554C:43 \
    --bi-switch 0x9230=0x9234:16 \
    --bi-switch 0x11958=0x1195C:4 \
    --bi-switch 0x12500=0x12504:4 \
    --native-hook 0x6178=acv_hook_spu1_flush_rs0 \
    --native-hook 0x6680=acv_hook_spu1_flush_rs \
    --native-hook 0x6E58=acv_hook_spu1_flush_fp \
    --native-hook 0x7638=acv_hook_spu1_flush_rs3 \
    --native-hook 0x7928=acv_hook_spu1_flush_rs2 \
    --native-hook 0x8128=acv_hook_spu1_flush_tex \
    --native-hook 0x8DA8=acv_hook_spu1_flush_vp_rt \
    --native-hook 0x9D50=acv_hook_spu1_flush_vp \
    --native-hook 0xA580=spu_hook_put_wait \
    --native-hook 0xA6F0=acv_hook_get_wait \
    --native-hook 0x12F90=acv_hook_jq_push \
    --native-hook 0x131E0=acv_hook_jq_trysync \
    --native-block 0x5420-0x5524=acv_hook_ring_fetch \
    --native-block 0x56E8-0x56F8=acv_hook_ring_post \
    -o work/spu-lifted/spu_0001_at_01A20380

#!/usr/bin/env python3
"""Lift raw SPU binaries (SPURS policy modules and job blobs) and register them.

A SPURS policy module or job binary is a raw position-independent blob, not an ELF: the
JobQueue PM inside libspurs_jq (16 KB, loaded at LS 0xA00), a job pushed by the game, ...
Each is wrapped as an SPU ELF at the local-store address it runs at, lifted with
spu_lifter.py, and registered by the FNV-1a-64 of the RAW bytes, which is what the runtime
fingerprints when it looks a workload's PM or a job up (adapted from Soulbrandt's
scripts/build_spu.py).

Inputs: <jobs dir>/<name>.bin plus <jobs dir>/jobs.json = {"<name>": {"base": "0xA00"}}.
Outputs: <lifted dir>/<name>/spu_recomp.c (next to the ELF images' lifts, which the port's
CMake globs) and <lifted dir>/jobmods_register.c, a constructor that registers them under
image ids from 100 up (the ELF images take 1..N).

    python3 scripts/build_spu_jobs.py --jobs work/spu-jobs --lifted work/spu-lifted
"""
import argparse, glob, json, os, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def fnv(b):
    h = 1469598103934665603      # ps3recomp's spu_workload_fingerprint basis: one digit short of FNV's, kept as is
    for x in b:
        h = ((h ^ x) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--jobs", default=os.path.join(ROOT, "work", "spu-jobs"))
    ap.add_argument("--lifted", default=os.path.join(ROOT, "work", "spu-lifted"))
    ap.add_argument("--ps3recomp", default=os.path.join(ROOT, "ps3recomp"))
    ap.add_argument("--eboot", default=os.path.join(ROOT, "work", "game", "EBOOT.elf"))
    ap.add_argument("--first-id", type=int, default=100)
    a = ap.parse_args(argv)
    tools = os.path.join(a.ps3recomp, "tools")
    wrap_fn = None

    def get_wrap():
        nonlocal wrap_fn
        if wrap_fn is None:
            if tools not in sys.path:
                sys.path.insert(0, tools)
            from wrap_spu_elf import wrap as _wrap
            wrap_fn = _wrap
        return wrap_fn

    _win_no_win = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
    with open(os.path.join(a.jobs, "jobs.json"), encoding="utf-8") as fp:
        manifest = json.load(fp)
    regs = []
    sig_regs = []
    ovl_regs = []
    for f in sorted(glob.glob(os.path.join(glob.escape(a.jobs), "*.bin"))):
        name = os.path.splitext(os.path.basename(f))[0]
        meta = manifest.get(name, {})
        base = int(str(meta.get("base", "0x0")), 0)
        entry = int(str(meta.get("entry", base)), 0)
        raw = open(f, "rb").read()
        out = os.path.join(a.lifted, name)
        os.makedirs(out, exist_ok=True)
        elf = os.path.join(out, name + ".elf")
        open(elf, "wb").write(get_wrap()(raw, base=base, entry=entry))
        cmd = [sys.executable, os.path.join(tools, "spu_lifter.py"), "--auto-functions", elf, "--regions",
               "--symbol-prefix", name + "_", "-o", out]
        code_end = meta.get("code_end")
        if code_end:
            cmd += ["--code-end", str(code_end)]
        extra_funcs = meta.get("extra_funcs")
        if "extra_funcs" not in meta and name == "jq_pm":
            extra_funcs = "0x5000,0x5838"
        if extra_funcs:
            cmd += ["--extra-funcs", str(extra_funcs)]
        print("+", " ".join(os.path.basename(c) if c.endswith(".py") else c for c in cmd), flush=True)
        r = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8", errors="replace", creationflags=_win_no_win)
        if r.returncode != 0:
            print(r.stdout[-2000:], r.stderr[-2000:], file=sys.stderr)
            return 1
        tail = [l for l in r.stdout.splitlines() if "function" in l.lower()][-2:]
        print("  " + " | ".join(tail))
        if meta.get("overlay_sig"):
            sig_regs.append((name, raw[:16], base, entry, len(raw)))
        else:
            fpn = int(str(meta.get("fp_bytes", len(raw))), 0)   # the kernel loads/fingerprints this much
            regs.append((name, fnv(raw[:fpn]), entry, len(raw)))

    # Streamed JobQueue job overlays (extracted from EBOOT.elf at ea - 0x10000 and
    # lifted at each deterministic libspurs_jq double-buffer LS base: Slot A 0x7C00
    # and Slot B (0x3F000 - size) & ~0x7F), plus FMOD runtime-streamed PIC DSP/codec
    # overlays (extracted from EBOOT.elf .text segments and lifted at each DSP's
    # deterministic LS slot inside fmodex_spurs.elf).
    jq_overlays = manifest.get("_jq_overlays", [
        {"name": "jq_edgegeom",  "ea": "0x01A25580", "size": 44064, "lsas": ["0x07C00", "0x34380"],
         "native_hooks": {"0x1F28": "acv_hook_edge_alloc_gate_{slot}", "0x2008": "acv_hook_edge_alloc_done_{slot}", "0x0B60": "acv_hook_edge_norm_{slot}", "0x45E0": "acv_hook_edge_xform_{slot}",
                          "0x49C0": "acv_hook_edge_cull_{slot}", "0x5C08": "acv_hook_edge_offset_idx_{slot}", "0x69F0": "acv_hook_edge_decomp_idx_{slot}",
                          "0x7388": "acv_hook_edge_decomp_v_{slot}",
                          "0x8060": "acv_hook_edge_skin_{slot}"},
         "native_blocks": {"0x0128-0x012C": "acv_hook_edge_job_end_{slot}",
                           "0x06B8-0x06D0": "acv_hook_edge_ring_wait_{slot}",
                           "0x2488-0x24BC": "acv_hook_edge_ring_store_{slot}"}},
        {"name": "jq_01A45A80",  "ea": "0x01A45A80", "size": 11632, "lsas": ["0x07C00", "0x3C280"]},
        {"name": "jq_01A48800",  "ea": "0x01A48800", "size": 10608, "lsas": ["0x07C00", "0x3C680"]},
        {"name": "jq_01A4B180",  "ea": "0x01A4B180", "size": 11376, "lsas": ["0x07C00", "0x3C380"]},
        {"name": "jq_01A4DE00",  "ea": "0x01A4DE00", "size": 13680, "lsas": ["0x07C00", "0x3BA80"]},
        {"name": "jq_01A51380",  "ea": "0x01A51380", "size": 10864, "lsas": ["0x07C00", "0x3C580"]},
        {"name": "jq_01A53E00",  "ea": "0x01A53E00", "size": 10736, "lsas": ["0x07C00", "0x3C600"]},
        {"name": "jq_01A56800",  "ea": "0x01A56800", "size": 21360, "lsas": ["0x07C00", "0x39C80"]},
        {"name": "jq_01A5BB80",  "ea": "0x01A5BB80", "size": 13040, "lsas": ["0x07C00", "0x3BD00"]},
        {"name": "jq_01A5EE80",  "ea": "0x01A5EE80", "size": 15472, "lsas": ["0x07C00", "0x3B380"]},
        {"name": "jq_01A62B00",  "ea": "0x01A62B00", "size": 28048, "lsas": ["0x07C00", "0x38200"]},
        {"name": "jq_01A69900",  "ea": "0x01A69900", "size": 26768, "lsas": ["0x07C00", "0x38700"]},
        {"name": "jq_01A70200",  "ea": "0x01A70200", "size": 27888, "lsas": ["0x07C00", "0x38300"]},
        {"name": "jq_01A76F00",  "ea": "0x01A76F00", "size": 18416, "lsas": ["0x07C00", "0x3A800"]},
        {"name": "jq_01A7B700",  "ea": "0x01A7B700", "size": 14448, "lsas": ["0x07C00", "0x3B780"]},
        {"name": "jq_01A7EF80",  "ea": "0x01A7EF80", "size": 12912, "lsas": ["0x07C00", "0x3BD80"]},
        {"name": "jq_01A82200",  "ea": "0x01A82200", "size": 13040, "lsas": ["0x07C00", "0x3BD00"]},
        {"name": "jq_01A85500",  "ea": "0x01A85500", "size": 22128, "lsas": ["0x07C00", "0x39980"]},
        {"name": "jq_01A8AB80",  "ea": "0x01A8AB80", "size": 13920, "lsas": ["0x07C00", "0x3B980"]},
        {"name": "jq_01A8E200",  "ea": "0x01A8E200", "size": 13280, "lsas": ["0x07C00", "0x3BC00"]},
        {"name": "jq_01A91600",  "ea": "0x01A91600", "size": 16496, "lsas": ["0x07C00", "0x3AF80"]},
        {"name": "jq_01A95680",  "ea": "0x01A95680", "size": 30704, "lsas": ["0x07C00", "0x37800"]},
        {"name": "jq_01A9CE80",  "ea": "0x01A9CE80", "size": 15456, "lsas": ["0x07C00", "0x3B380"]},
        {"name": "jq_01AA0B00",  "ea": "0x01AA0B00", "size": 12000, "lsas": ["0x07C00", "0x3C100"]},
        {"name": "jq_01AA3A00",  "ea": "0x01AA3A00", "size": 13536, "lsas": ["0x07C00", "0x3BB00"]},
        {"name": "jq_01AA6F00",  "ea": "0x01AA6F00", "size": 12000, "lsas": ["0x07C00", "0x3C100"]},
        {"name": "jq_01AA9E00",  "ea": "0x01AA9E00", "size": 29680, "lsas": ["0x07C00", "0x37C00"]},
        {"name": "fmod_codec_raw",      "ea": "0x01AD5680", "size": 11728, "lsas": ["0x19380"], "entry_off": "0x1C8", "extra_offs": ["0x380", "0x440"]},
        {"name": "fmod_dsp_compressor", "ea": "0x01ADBC80", "size":  2144, "lsas": ["0x14800"], "entry_off": "0x48",  "extra_offs": ["0x718"]},
        {"name": "fmod_dsp_distortion", "ea": "0x01AE0800", "size":  1920, "lsas": ["0x147A0"], "entry_off": "0x48",  "extra_offs": ["0x640"]},
        {"name": "fmod_dsp_echo",       "ea": "0x01AE1400", "size":  5120, "lsas": ["0x148A0"], "entry_off": "0x48",  "extra_offs": ["0x1240"]},
        {"name": "fmod_dsp_flange",     "ea": "0x01AE2C80", "size":  1968, "lsas": ["0x1C410"], "entry_off": "0x48",  "extra_offs": ["0x670"]},
        {"name": "fmod_dsp_highpass",   "ea": "0x01AE3900", "size":  6304, "lsas": ["0x14940"], "entry_off": "0x48",  "extra_offs": ["0x1748"]},
        {"name": "fmod_dsp_lowpass_s",  "ea": "0x01AEAE00", "size":  4416, "lsas": ["0x14820"], "entry_off": "0x48",  "extra_offs": ["0xF68"]},
        {"name": "fmod_dsp_parameq",    "ea": "0x01AEDA00", "size":  5152, "lsas": ["0x148C0"], "entry_off": "0x48",  "extra_offs": ["0x1270"]},
        {"name": "fmod_dsp_sfxreverb",  "ea": "0x01AF2B80", "size": 11920, "lsas": ["0x1C6A0"], "entry_off": "0x2BC0", "extra_offs": ["0x2C38", "0x2CA0"]},
    ])
    if jq_overlays and os.path.isfile(a.eboot):
        eboot = open(a.eboot, "rb").read()
        # Validate all overlays completely before creating any output directories or artifacts.
        validated_ovs = []
        for ov in jq_overlays:
            name = ov["name"]
            ea = int(str(ov["ea"]), 0)
            sz = int(ov["size"])
            entry_off = int(str(ov.get("entry_off", "0")), 0)
            extra_offs = [int(str(x), 0) for x in ov.get("extra_offs", [])]
            native_hooks = [(int(str(k), 0), str(v)) for k, v in ov.get("native_hooks", {}).items()]
            native_blocks = []
            for k, v in ov.get("native_blocks", {}).items():
                b0, b1 = (int(x, 0) for x in str(k).split("-"))
                if not (0 <= b0 < b1 <= sz) or ((b0 | b1) & 3) != 0:
                    print(f"ERROR: overlay {name} invalid native_block {k} for size={sz}", file=sys.stderr)
                    return 1
                native_blocks.append((b0, b1, str(v)))
            lsas = [int(str(x), 0) for x in ov.get("lsas", [])]
            foff = ea - 0x10000
            if foff < 0 or sz <= 0 or (sz & 15) != 0 or sz > 0x40000 or foff + sz > len(eboot):
                print(
                    f"ERROR: invalid _jq_overlays entry {name}: ea=0x{ea:08X} foff={foff} size={sz} "
                    f"(eboot_len={len(eboot)})",
                    file=sys.stderr,
                )
                return 1
            if not lsas:
                print(f"ERROR: overlay {name} has empty lsas", file=sys.stderr)
                return 1
            if entry_off < 0 or entry_off >= sz or (entry_off & 3) != 0:
                print(f"ERROR: overlay {name} invalid entry_off=0x{entry_off:X} for size={sz}", file=sys.stderr)
                return 1
            for o in extra_offs:
                if o < 0 or o >= sz or (o & 3) != 0:
                    print(f"ERROR: overlay {name} invalid extra_off=0x{o:X} for size={sz}", file=sys.stderr)
                    return 1
            for h_off, _ in native_hooks:
                if h_off < 0 or h_off >= sz or (h_off & 3) != 0:
                    print(f"ERROR: overlay {name} invalid native_hook offset=0x{h_off:X} for size={sz}", file=sys.stderr)
                    return 1
            is_jq = name.startswith("jq_")
            if is_jq:
                expected_lsas = [0x07C00, (0x3F000 - sz) & ~0x7F]
                if lsas != expected_lsas:
                    print(
                        f"ERROR: JobQueue overlay {name} lsas={[hex(x) for x in lsas]} "
                        f"must match canonical Slot A/B {[hex(x) for x in expected_lsas]}",
                        file=sys.stderr,
                    )
                    return 1
            for lsa in lsas:
                align = 0x7F if is_jq else 0xF
                if lsa < 0 or (lsa & align) != 0 or lsa + sz > 0x40000:
                    print(
                        f"ERROR: overlay {name} lsa=0x{lsa:05X} size={sz} misaligned or exceeds 256 KB LS",
                        file=sys.stderr,
                    )
                    return 1
            validated_ovs.append((name, ea, foff, sz, entry_off, extra_offs, native_hooks, native_blocks, lsas))

        for name, ea, foff, sz, entry_off, extra_offs, native_hooks, native_blocks, lsas in validated_ovs:
            raw = eboot[foff : foff + sz]
            for idx, lsa in enumerate(lsas):
                slot = "a" if idx == 0 else "b"
                vname = f"{name}_{slot}"
                out = os.path.join(a.lifted, vname)
                os.makedirs(out, exist_ok=True)
                elf = os.path.join(out, vname + ".elf")
                open(elf, "wb").write(get_wrap()(raw, base=lsa, entry=lsa + entry_off))
                cmd = [sys.executable, os.path.join(tools, "spu_lifter.py"), "--auto-functions", elf, "--regions",
                       "--symbol-prefix", vname + "_", "-o", out]
                if extra_offs:
                    cmd += ["--extra-funcs", ",".join(f"0x{lsa + o:X}" for o in extra_offs)]
                for h_off, h_sym in native_hooks:
                    cmd += ["--native-hook", f"0x{lsa + h_off:X}={h_sym.format(slot=slot)}"]
                for b0, b1, b_sym in native_blocks:
                    cmd += ["--native-block", f"0x{lsa + b0:X}-0x{lsa + b1:X}={b_sym.format(slot=slot)}"]
                print("+", vname, f"ea=0x{ea:08X} lsa=0x{lsa:05X} size={sz}", flush=True)
                r = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8", errors="replace", creationflags=_win_no_win)
                if r.returncode != 0:
                    print(r.stdout[-2000:], r.stderr[-2000:], file=sys.stderr)
                    return 1
                tail = [l for l in r.stdout.splitlines() if "function" in l.lower()][-1:]
                print("  " + " | ".join(tail))
                ovl_regs.append((vname, ea, lsa, sz))

    # Raw CellSpursJobChain worker binaries extracted from EBOOT.elf (staged at
    # LS 0 by spurs_job.c and dispatched by FNV-1a-64 via spu_workload_dispatch_job).
    jc_jobs = manifest.get("_jc_jobs", [
        {"name": "jc_01A21F00", "ea": "0x01A21F00", "size": 13920},
    ])
    if jc_jobs and os.path.isfile(a.eboot):
        eboot_jc = open(a.eboot, "rb").read()
        for jb in jc_jobs:
            name = jb["name"]
            ea = int(str(jb["ea"]), 0)
            sz = int(jb["size"])
            foff = ea - 0x10000
            if foff < 0 or sz <= 0 or (sz & 15) != 0 or sz > 0x40000 or foff + sz > len(eboot_jc):
                print(
                    f"ERROR: invalid _jc_jobs entry {name}: ea=0x{ea:08X} foff={foff} size={sz} "
                    f"(eboot_len={len(eboot_jc)})",
                    file=sys.stderr,
                )
                return 1
            raw = eboot_jc[foff : foff + sz]
            out = os.path.join(a.lifted, name)
            os.makedirs(out, exist_ok=True)
            elf = os.path.join(out, name + ".elf")
            open(elf, "wb").write(get_wrap()(raw, base=0, entry=0))
            cmd = [sys.executable, os.path.join(tools, "spu_lifter.py"), "--auto-functions", elf, "--regions",
                   "--symbol-prefix", name + "_", "-o", out]
            print("+", name, f"ea=0x{ea:08X} base=0x0 size={sz}", flush=True)
            r = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8", errors="replace", creationflags=_win_no_win)
            if r.returncode != 0:
                print(r.stdout[-2000:], r.stderr[-2000:], file=sys.stderr)
                return 1
            tail = [l for l in r.stdout.splitlines() if "function" in l.lower()][-1:]
            print("  " + " | ".join(tail))
            regs.append((name, fnv(raw), 0, sz))

    L = ["/* jobmods_register.c -- GENERATED by scripts/build_spu_jobs.py: raw SPU binaries (policy",
         " * modules, job blobs) wrapped and lifted at their load address, registered by the FNV-1a-64",
         " * of the raw bytes, which is what cellSpurs AddWorkload / the job dispatch fingerprint. */",
         '#include "spu_workload.h"', "",
         "extern void spu_begin_image(int image_id);",
         "extern void spu_overlay_register_region_at(uint32_t content_ea, uint32_t lsa, uint32_t span, int image_id);",
         "extern void spu_overlay_register_sig_region_at(const uint8_t sig[16], uint32_t lsa, uint32_t span, int image_id);",
         ""]
    for name, fp, ent, n in regs:
        L.append(f"extern void {name}_spu_func_{ent:08X}(spu_context*);")
        L.append(f"extern void {name}_spu_recomp_register(void);")
    for name, sig, base, ent, n in sig_regs:
        L.append(f"extern void {name}_spu_recomp_register(void);")
    for vname, ea, lsa, sz in ovl_regs:
        L.append(f"extern void {vname}_spu_recomp_register(void);")
    L += ["", "void acv_spu_jobs_register_all(void)", "{"]
    next_id = a.first_id
    for name, fp, ent, n in regs:
        iid = next_id; next_id += 1
        L.append(f"    spu_begin_image({iid}); {name}_spu_recomp_register();")
        L.append(f'    spu_workload_register_img(0x{fp:016X}ULL, {name}_spu_func_{ent:08X}, {iid}, "{name}");   /* {n} bytes at LS 0x{ent:X} */')
    for name, sig, base, ent, n in sig_regs:
        iid = next_id; next_id += 1
        sig_c = ", ".join(f"0x{b:02X}" for b in sig)
        L.append(f"    spu_begin_image({iid}); {name}_spu_recomp_register();")
        L.append(f"    {{ static const uint8_t sig[16] = {{{sig_c}}}; spu_overlay_register_sig_region_at(sig, 0x{base:05X}u, {n}u, {iid}); }}   /* {name} (entry 0x{ent:X}) */")
    for vname, ea, lsa, sz in ovl_regs:
        iid = next_id; next_id += 1
        L.append(f"    spu_begin_image({iid}); {vname}_spu_recomp_register();")
        L.append(f"    spu_overlay_register_region_at(0x{ea:08X}u, 0x{lsa:05X}u, {sz}u, {iid});   /* {vname} */")
    L += ["    spu_begin_image(0);", "}", "",
          "#ifndef PS3_GAME_MODULE",
          "__attribute__((constructor)) static void acv_spu_jobs_autoreg(void) { acv_spu_jobs_register_all(); }",
          "#endif", ""]
    with open(os.path.join(a.lifted, "jobmods_register.c"), "w", encoding="utf-8") as fp:
        fp.write("\n".join(L))
    for name, fp, ent, n in regs:
        print(f"  {name}: fp=0x{fp:016X} entry=0x{ent:X} ({n} bytes)")
    print(f"  + {len(ovl_regs)} streamed JQ job overlays registered (ids {a.first_id + len(regs)}..{next_id - 1})")
    print("wrote", os.path.join(a.lifted, "jobmods_register.c"))
    return 0


if __name__ == "__main__":
    sys.exit(main())

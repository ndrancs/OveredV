/* dl_static_heap.h: Zero-relift enlargement of AppMemoryManager's 4 MB
 * DLStaticHeap (g_DLStaticHeap) to 32 MB for Armored Core V (BLUS30516 v01.03)
 * and Armored Core: Verdict Day (BLUS31194 v01.02) (GitHub Issue #27).
 *
 * Both titles initialize g_DLStaticHeap once at boot with a fixed 4 MB
 * (0x00400000) buffer sized for PS3's 256 MB RAM budget. Over multi-sortie
 * sessions (10+ missions + Garage/Assemble model loads + FMOD/UI/Lua/NVG
 * container churn), g_DLStaticHeap fragments/exhausts and NVHnavUtil's
 * DLVector growth receives NULL from DLStaticHeap::AllocateAligned, triggering
 * DL_PANIC "<NULL>(274): Transaction failed. See above message for detail."
 *
 * GetOrInitDLStaticHeap (ACV 0x001E60A8 / ACVD 0x001DF9D8) invokes
 * DLHeapManager::vtable[+0x04] (RegisterHeapName) via ps3_indirect_call
 * immediately after InitDLStaticHeap returns and before g_DLStaticHeap is
 * handed to its first caller. Intercepting that virtual call lets the host
 * commit a dedicated 32 MB guest slab at [0x4CC00000, 0x4EC00000) (strictly
 * < 0x50000000 for LV2/SPU checks, below DLTemporaryHeap [0x4F000000, 0x50000000),
 * and without advancing g_sys_mem_bump_ptr so deterministic SPURS_ROUND_NOTIFY_SKIP
 * addresses 0x40459180 / 0x48859180 remain untouched), unregister the initial
 * 4 MB interval from DLAllocatorRegistry, re-initialize g_DLStaticHeap in
 * place over the 32 MB slab, and register [base, base + 32 MB). */
#pragma once

#include <stdint.h>
#include <stdlib.h>

namespace acv {

constexpr uint32_t kDlStaticHeapPoolBase     = 0x4CC00000u;
constexpr uint32_t kDlStaticHeapPoolLimit    = 0x4F000000u;
constexpr uint32_t kDlStaticHeapRetailBytes  = 4u * 1024u * 1024u;
constexpr uint32_t kDlStaticHeapDefaultMb    = 32u;
constexpr uint32_t kDlStaticHeapMinMb        = 8u;
constexpr uint32_t kDlStaticHeapMaxMb        =
    (kDlStaticHeapPoolLimit - kDlStaticHeapPoolBase) / (1024u * 1024u); /* 36 MB */

struct DlStaticHeapLayout {
    uint32_t reg_hook_fn_ea;       /* DLHeapManager::vt[+0x04] target */
    uint32_t expected_reg_r4;      /* static descriptor/name arg passed in r4 */
    uint32_t expected_reg_r5;      /* heap category arg passed in r5 (2) */
    uint32_t ptr_global_ea;        /* BSS pointer holding &g_DLStaticHeap */
    uint32_t heap_ea;              /* &g_DLStaticHeap (DLSegregatedHeap) */
    uint32_t adapter_ea;           /* embedded DLHeapAllocatorAdapter */
    uint32_t adapter_buf_off;      /* offset inside adapter storing raw buf EA */
    uint32_t old_size_bytes;       /* retail static heap size (4 MB) */
    uint32_t helper_toc;           /* r2 TOC for helper functions below */
    uint32_t unreg_adapter_fn_ea;  /* DLAllocatorRegistry::UnregisterAdapter(r3=adapter) */
    uint32_t heap_ctor_fn_ea;      /* DLSegregatedHeap::Ctor(r3=heap) */
    uint32_t heap_init_fn_ea;      /* DLSegregatedHeap::Init(r3=heap, r4=buf, r5=sz, r6=0) */
    uint32_t reg_range_fn_ea;      /* DLAllocatorRegistry::RegisterRange(r3=adapter, r4=buf, r5=sz, r6=0, r7=tmp16) */
};

inline constexpr DlStaticHeapLayout dl_static_heap_layout_acv()
{
    /* Verified against BLUS30516 v01.03 EBOOT.elf (TOC 0x01D0E298):
     *   func_001E5F08 / func_001E60A8 -> DLHeapManager::GetInstance (0x011E7D9C -> 0x011E8348)
     *   installs vt 0x01B7DFF8 -> vt[+0x04] = 0x011E6720 (OPD 0x01CDBCE8).
     *   g_DLStaticHeap = 0x01F42C80, adapter = 0x01F42CE0 (+0x60), ptr = 0x01F42C70. */
    return DlStaticHeapLayout{
        0x011E6720u,
        0x01C09408u,
        2u,
        0x01F42C70u,
        0x01F42C80u,
        0x01F42CE0u,
        0x0Cu,
        kDlStaticHeapRetailBytes,
        0x01D0E298u,
        0x011B43C8u,
        0x01209F18u,
        0x0120A320u,
        0x011B44C8u,
    };
}

inline constexpr DlStaticHeapLayout dl_static_heap_layout_acvd()
{
    /* Verified against BLUS31194 v01.02 EBOOT.elf (primary TOC 0x01DACEC0,
     * Dantelion2 KR secondary TOC 0x01DDCDF0):
     *   func_001DF848 / func_001DF9D8 -> DLHeapManager::GetInstance (0x01327C1C -> 0x01327428)
     *   installs vt 0x01CFB178 -> vt[+0x04] = 0x013269E8 (OPD 0x01D7FB08).
     *   g_DLStaticHeap = 0x01F6DF20, adapter = 0x01F6E060 (+0x140), ptr = 0x01F6DF10. */
    return DlStaticHeapLayout{
        0x013269E8u,
        0x01D289A8u,
        2u,
        0x01F6DF10u,
        0x01F6DF20u,
        0x01F6E060u,
        0x0Cu,
        kDlStaticHeapRetailBytes,
        0x01DDCDF0u,
        0x012B6E88u,
        0x012BC128u,
        0x012BC828u,
        0x012B6F88u,
    };
}

inline uint32_t parse_dl_static_heap_bytes(const char* env_mb)
{
    if (!env_mb || *env_mb == '\0') {
        return kDlStaticHeapDefaultMb * 1024u * 1024u;
    }
    char* endp = nullptr;
    const long val = strtol(env_mb, &endp, 10);
    if (endp == env_mb) {
        return kDlStaticHeapDefaultMb * 1024u * 1024u;
    }
    if (val <= 0) {
        return 0u; /* explicitly disabled: keep retail 4 MB */
    }
    uint32_t mb = static_cast<uint32_t>(val);
    if (mb < kDlStaticHeapMinMb) mb = kDlStaticHeapMinMb;
    if (mb > kDlStaticHeapMaxMb) mb = kDlStaticHeapMaxMb;
    return mb * 1024u * 1024u;
}

inline bool should_resize_dl_static_heap(const DlStaticHeapLayout& cfg,
                                         bool already_resized,
                                         uint32_t r4,
                                         uint32_t r5,
                                         uint32_t ptr_global_val)
{
    if (already_resized || cfg.reg_hook_fn_ea == 0u) return false;
    return r4 == cfg.expected_reg_r4 &&
           r5 == cfg.expected_reg_r5 &&
           ptr_global_val == cfg.heap_ea;
}

} // namespace acv

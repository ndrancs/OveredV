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

#include "overed_sku.h"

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

inline DlStaticHeapLayout dl_static_heap_layout_for_sku(const overed::SkuDescriptor& sku)
{
    if (!sku.hooks_ready) return DlStaticHeapLayout{};
    const auto& h = sku.heap;
    return DlStaticHeapLayout{
        h.static_reg_hook_fn_ea,
        h.static_expected_reg_r4,
        h.static_expected_reg_r5,
        h.static_ptr_global_ea,
        h.static_heap_ea,
        h.static_adapter_ea,
        h.static_adapter_buf_off,
        h.static_old_size_bytes,
        h.static_helper_toc,
        h.static_unreg_adapter_fn_ea,
        h.static_heap_ctor_fn_ea,
        h.static_heap_init_fn_ea,
        h.static_reg_range_fn_ea,
    };
}

inline DlStaticHeapLayout dl_static_heap_layout_acv()
{
    return dl_static_heap_layout_for_sku(overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516));
}

inline DlStaticHeapLayout dl_static_heap_layout_acvd()
{
    return dl_static_heap_layout_for_sku(overed::sku_descriptor(overed::SkuId::AcvdUs_BLUS31194));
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

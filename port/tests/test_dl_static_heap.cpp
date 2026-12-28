#include "dl_static_heap.h"

#include <cassert>
#include <cstdio>

int main()
{
    using namespace acv;

    /* 1. Dedicated slab bounds & environment parsing ([0x4CC00000, 0x4F000000) < 0x50000000). */
    assert(kDlStaticHeapPoolBase == 0x4CC00000u);
    assert(kDlStaticHeapPoolLimit == 0x4F000000u);
    assert(kDlStaticHeapMaxMb == 36u);
    assert(kDlStaticHeapPoolBase + kDlStaticHeapMaxMb * 1024u * 1024u <= kDlStaticHeapPoolLimit);
    assert(parse_dl_static_heap_bytes(nullptr) == 32u * 1024u * 1024u);
    assert(parse_dl_static_heap_bytes("") == 32u * 1024u * 1024u);
    assert(parse_dl_static_heap_bytes("invalid") == 32u * 1024u * 1024u);
    assert(parse_dl_static_heap_bytes("0") == 0u);
    assert(parse_dl_static_heap_bytes("-4") == 0u);
    assert(parse_dl_static_heap_bytes("4") == 8u * 1024u * 1024u);
    assert(parse_dl_static_heap_bytes("24") == 24u * 1024u * 1024u);
    assert(parse_dl_static_heap_bytes("32") == 32u * 1024u * 1024u);
    assert(parse_dl_static_heap_bytes("128") == 36u * 1024u * 1024u);

    /* 2. ACV BLUS30516 v01.03 layout & trigger gate. */
    const DlStaticHeapLayout acv_cfg = dl_static_heap_layout_acv();
    assert(acv_cfg.reg_hook_fn_ea == 0x011E6720u);
    assert(acv_cfg.heap_ea + 0x60u == acv_cfg.adapter_ea);
    assert(acv_cfg.adapter_ea + acv_cfg.adapter_buf_off == 0x01F42CECu);
    assert(should_resize_dl_static_heap(
        acv_cfg, false, 0x01C09408u, 2u, 0x01F42C80u));
    assert(!should_resize_dl_static_heap(
        acv_cfg, true, 0x01C09408u, 2u, 0x01F42C80u));
    assert(!should_resize_dl_static_heap(
        acv_cfg, false, 0x01C09408u, 1u, 0x01F42C80u));
    assert(!should_resize_dl_static_heap(
        acv_cfg, false, 0x01C09408u, 2u, 0u));

    /* 3. ACVD BLUS31194 v01.02 layout & trigger gate. */
    const DlStaticHeapLayout acvd_cfg = dl_static_heap_layout_acvd();
    assert(acvd_cfg.reg_hook_fn_ea == 0x013269E8u);
    assert(acvd_cfg.heap_ea + 0x140u == acvd_cfg.adapter_ea);
    assert(acvd_cfg.adapter_ea + acvd_cfg.adapter_buf_off == 0x01F6E06Cu);
    assert(should_resize_dl_static_heap(
        acvd_cfg, false, 0x01D289A8u, 2u, 0x01F6DF20u));
    assert(!should_resize_dl_static_heap(
        acvd_cfg, true, 0x01D289A8u, 2u, 0x01F6DF20u));
    assert(!should_resize_dl_static_heap(
        acvd_cfg, false, 0xdeadbeefu, 2u, 0x01F6DF20u));

    std::printf("[test_dl_static_heap] ALL TESTS PASSED\n");
    return 0;
}

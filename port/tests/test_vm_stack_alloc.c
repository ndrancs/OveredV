/*
 * port/tests/test_vm_stack_alloc.c
 *
 * Regression unit tests for vm_stack_alloc recycling & guard-page restoration
 * (GitHub Issue #27: ACVD mission-load DL_PANIC "User stack region is out of memory"
 * after >2,000 short-lived worker thread + callback stack allocations).
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vm.h"

uint8_t* vm_base = NULL;
uint32_t ppu_vm_size = 0;

static void test_issue27_thread_churn_no_oom(void)
{
    vm_stack_alloc sa;
    vm_stack_alloc_init(&sa);

    /* Permanent boot threads: main (512 KB), vblank (64 KB), 24 daemon threads (64 KB each) */
    uint32_t main_st = vm_stack_allocate(&sa, 0x80000u);
    uint32_t vblk_st = vm_stack_allocate(&sa, 0x10000u);
    assert(main_st != 0);
    assert(vblk_st != 0);

    uint32_t daemons[24];
    for (int i = 0; i < 24; i++) {
        daemons[i] = vm_stack_allocate(&sa, 0x10000u);
        assert(daemons[i] != 0);
    }
    const uint32_t steady_watermark = sa.next_addr;

    /* Churn 5,000 short-lived menu/loading worker threads + per-thread 128 KB callback stacks
     * (~1.05 GB cumulative > 4x VM_STACK_REGION 256 MB). */
    for (int iter = 0; iter < 5000; iter++) {
        uint32_t w1 = vm_stack_allocate(&sa, 0x10000u);
        uint32_t cb1 = vm_stack_allocate(&sa, 0x20000u);
        uint32_t w2 = vm_stack_allocate(&sa, 0x40000u);
        assert(w1 != 0 && cb1 != 0 && w2 != 0);

        /* Free out of allocation order to exercise both free-list merge and bump rewind */
        if ((iter & 1) == 0) {
            vm_stack_free(&sa, cb1, 0x20000u);
            vm_stack_free(&sa, w1, 0x10000u);
            vm_stack_free(&sa, w2, 0x40000u);
        } else {
            vm_stack_free(&sa, w2, 0x40000u);
            vm_stack_free(&sa, w1, 0x10000u);
            vm_stack_free(&sa, cb1, 0x20000u);
        }
    }

    assert(sa.free_count == 0);
    assert(sa.next_addr == steady_watermark);

    /* Now spawn Ac4SortieScene + ActivateGraphics + AI_Lua_GC + RAYCAST + CollisionSystem */
    uint32_t sortie = vm_stack_allocate(&sa, 0x80000u);
    uint32_t act_gfx = vm_stack_allocate(&sa, 0x10000u);
    uint32_t lua_gc = vm_stack_allocate(&sa, 0x10000u);
    uint32_t raycast = vm_stack_allocate(&sa, 0x40000u);
    uint32_t collision = vm_stack_allocate(&sa, 0x40000u);
    assert(sortie != 0);
    assert(act_gfx != 0);
    assert(lua_gc != 0);
    assert(raycast != 0);
    assert(collision != 0);
    assert(sa.next_addr < VM_STACK_BASE + 0x00800000u);

    /* Cleanup */
    vm_stack_free(&sa, collision, 0x40000u);
    vm_stack_free(&sa, raycast, 0x40000u);
    vm_stack_free(&sa, lua_gc, 0x10000u);
    vm_stack_free(&sa, act_gfx, 0x10000u);
    vm_stack_free(&sa, sortie, 0x80000u);
    for (int i = 23; i >= 0; i--) {
        vm_stack_free(&sa, daemons[i], 0x10000u);
    }
    vm_stack_free(&sa, vblk_st, 0x10000u);
    vm_stack_free(&sa, main_st, 0x80000u);
    assert(sa.free_count == 0);
    assert(sa.next_addr == VM_STACK_BASE);
}

static void test_guard_page_restore_on_coalesce(void)
{
    /* Allocate three 64 KB stacks A, B, C inside a live VM mapping, keep C pinned so
     * next_addr cannot simply rewind, free A & B, then allocate a single 128 KB stack D
     * spanning A + B's old guard page and write across every byte of D. */
    vm_stack_alloc sa;
    vm_stack_alloc_init(&sa);

    uint32_t a = vm_stack_allocate(&sa, 0x10000u);
    uint32_t b = vm_stack_allocate(&sa, 0x10000u);
    uint32_t c = vm_stack_allocate(&sa, 0x10000u);
    assert(a != 0 && b != 0 && c != 0);

    vm_stack_free(&sa, b, 0x10000u);
    vm_stack_free(&sa, a, 0x10000u);
    assert(sa.free_count == 1);

    uint32_t d = vm_stack_allocate(&sa, 0x20000u);
    assert(d == a);

    uint8_t* host_d = (uint8_t*)vm_to_host(d);
    memset(host_d, 0xA5, 0x20000u);
    for (size_t i = 0; i < 0x20000u; i += 256) {
        assert(host_d[i] == 0xA5);
    }

    vm_stack_free(&sa, d, 0x20000u);
    vm_stack_free(&sa, c, 0x10000u);
    assert(sa.free_count == 0);
    assert(sa.next_addr == VM_STACK_BASE);
}

static void test_invalid_and_double_free_safety(void)
{
    vm_stack_alloc sa;
    vm_stack_alloc_init(&sa);

    assert(vm_stack_allocate(&sa, 0) == 0);
    assert(vm_stack_allocate(&sa, 0xFFFFFFFFu) == 0);
    assert(vm_stack_allocate(&sa, VM_STACK_REGION) == 0);

    uint32_t s1 = vm_stack_allocate(&sa, 0x10000u);
    uint32_t s2 = vm_stack_allocate(&sa, 0x10000u);
    assert(s1 != 0 && s2 != 0);

    /* Unaligned, zero, out-of-bounds, and double frees must be ignored safely */
    vm_stack_free(&sa, 0, 0x10000u);
    vm_stack_free(&sa, s1, 0);
    vm_stack_free(&sa, s1 + 16u, 0x10000u);
    vm_stack_free(&sa, VM_STACK_BASE - 0x1000u, 0x10000u);

    vm_stack_free(&sa, s1, 0x10000u);
    assert(sa.free_count == 1);
    const uint32_t saved_next = sa.next_addr;
    const uint32_t saved_sz = sa.free_list[0].size;

    /* Duplicate free of s1 must be rejected without corrupting free_list */
    vm_stack_free(&sa, s1, 0x10000u);
    assert(sa.free_count == 1);
    assert(sa.next_addr == saved_next);
    assert(sa.free_list[0].size == saved_sz);

    vm_stack_free(&sa, s2, 0x10000u);
    assert(sa.free_count == 0);
    assert(sa.next_addr == VM_STACK_BASE);
}

int main(void)
{
    int32_t rc = vm_init();
    if (rc != CELL_OK) {
        fprintf(stderr, "SKIP: vm_init returned 0x%08X\n", (unsigned)rc);
        return 0;
    }

    test_issue27_thread_churn_no_oom();
    test_guard_page_restore_on_coalesce();
    test_invalid_and_double_free_safety();

    vm_shutdown();
    printf("PASS: test_vm_stack_alloc (all 3 suites)\n");
    return 0;
}

/* Unit tests for port/acv_jq_native.c: descriptor validation, multi-threaded
 * execution, ring-transaction push-order gate, and queue drain waits. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"

/* Host runtime symbols expected by acv_jq_native.c */
uint8_t* vm_base = NULL;
uint32_t g_gcm_park_ea = 0;
uint32_t g_gcm_park_sync_req = 0;
uint32_t g_gcm_park_synced = 0;

static uint8_t s_guest_mem[0x01A40000u];

typedef void (*mock_fn)(spu_context*);

#include "../acv_jq_native.c"

static void test_setenv(const char* k, const char* v)
{
#ifdef _WIN32
    assert(_putenv_s(k, v) == 0);
#else
    assert(setenv(k, v, 1) == 0);
#endif
}

static unsigned s_order_log[512];
static unsigned s_order_count = 0;
static int s_parked_seen = 0;
static int s_unparked_seen = 0;

static void fake_edge_job(spu_context* ctx)
{
    /* Read job seq tag stored in descriptor +0x70 (big-endian) */
    const uint32_t tag = jqn_be32(ctx->ls + JQN_DESC_LS + 0x70u);
    const uint32_t hole = jqn_be32(ctx->ls + JQN_DESC_LS + 0x74u);
    /* Simulate staggered work before the ring transaction so threads race */
    if ((tag & 3u) == 0u) jqn_yield();
    assert(acv_jqn_alloc_gate(ctx) == 1);
    const unsigned pos = s_order_count++;
    assert(pos < 512u);
    s_order_log[pos] = tag;
    /* Verify RSX-parked demand-sync handshake while holding the ring transaction lock */
    if (tag == 42u) {
        __atomic_store_n(&g_gcm_park_synced, hole, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gcm_park_ea, hole, __ATOMIC_RELEASE);
        assert(acv_jqn_rsx_parked(ctx) == 1);
        s_parked_seen = 1;
        __atomic_store_n(&g_gcm_park_ea, hole + 0x100u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gcm_park_synced, 0u, __ATOMIC_RELEASE);
        assert(acv_jqn_rsx_parked(ctx) == 0);
        s_unparked_seen = 1;
        __atomic_store_n(&g_gcm_park_ea, 0u, __ATOMIC_RELEASE);
    }
    acv_jqn_alloc_done(ctx);
    ctx->pc = JQN_RETURN_LS;
}

int spu_run_with_halt(void (*entry)(spu_context*), spu_context* ctx)
{
    entry(ctx);
    return 0;
}

jqn_fn spu_lookup(uint32_t addr, int image_id)
{
    if (addr == JQN_BIN_LS && image_id == 103) return fake_edge_job;
    return NULL;
}

static void make_valid_desc(uint8_t d[JQN_DESC_SIZE], uint32_t tag)
{
    memset(d, 0, JQN_DESC_SIZE);
    jqn_put32(d + 0x04, JQN_BIN_EA);
    /* sizeBinary >> 4 */
    d[0x08] = (uint8_t)((JQN_BIN_SIZE >> 4) >> 8);
    d[0x09] = (uint8_t)((JQN_BIN_SIZE >> 4) & 0xFFu);
    /* 1 DMA input list entry (8 bytes) */
    d[0x0A] = 0;
    d[0x0B] = 8;
    /* ioBuffer = 256 bytes */
    jqn_put32(d + 0x14, 256u);
    /* stack = 0x2000 (>> 4 = 0x200), scratch = 0x100 (>> 4 = 0x10) */
    d[0x1C] = 0x02; d[0x1D] = 0x00;
    d[0x1E] = 0x00; d[0x1F] = 0x10;
    /* Input DMA list entry 0: 64 bytes at 16-byte aligned EA 0x20000 */
    jqn_put32(d + 0x30, 64u);
    jqn_put32(d + 0x34, 0x20000u);
    /* Tag and synthetic RSX hole EA for test verification */
    jqn_put32(d + 0x70, tag);
    jqn_put32(d + 0x74, 0x20100000u + tag * 0x100u);
}

static void test_desc_validation(void)
{
    uint8_t d[JQN_DESC_SIZE];
    uint32_t top = 0;
    make_valid_desc(d, 0);
    assert(jqn_desc_ok(d, &top) == 1);
    assert(top > JQN_IO_LS && top <= JQN_LIMIT_LS);

    /* Unaligned EA for sz >= 16 must be rejected (prevents lsa overlap in jqn_run) */
    jqn_put32(d + 0x34, 0x20004u);
    assert(jqn_desc_ok(d, &top) == 0);

    /* Sub-16-byte transfer with natural alignment is allowed */
    jqn_put32(d + 0x30, 4u);
    jqn_put32(d + 0x34, 0x20004u);
    assert(jqn_desc_ok(d, &top) == 1);

    /* Out-of-bounds EA rejected */
    jqn_put32(d + 0x34, 0x00001000u);
    assert(jqn_desc_ok(d, &top) == 0);

    /* Wrong binary EA rejected */
    make_valid_desc(d, 0);
    jqn_put32(d + 0x04, JQN_BIN_EA + 0x100u);
    assert(jqn_desc_ok(d, &top) == 0);

    /* ACVD title selection switches expected binary EA / size / ioBuffer LS */
    test_setenv("OVERED_TITLE", "acvd");
    jqn_select_title_params();
    assert(s_bin_ea == JQN_ACVD_BIN_EA);
    assert(s_bin_size == JQN_ACVD_BIN_SIZE);
    assert(s_io_ls == JQN_ACVD_IO_LS);
    make_valid_desc(d, 0);
    assert(jqn_desc_ok(d, &top) == 0); /* ACV EA rejected when ACVD active */
    jqn_put32(d + 0x04, JQN_ACVD_BIN_EA);
    d[0x08] = (uint8_t)((JQN_ACVD_BIN_SIZE >> 4) >> 8);
    d[0x09] = (uint8_t)((JQN_ACVD_BIN_SIZE >> 4) & 0xFFu);
    assert(jqn_desc_ok(d, &top) == 1);
    assert(top > JQN_ACVD_IO_LS && top <= JQN_LIMIT_LS);

    /* Restore ACV defaults for subsequent multi-thread push test */
    test_setenv("OVERED_TITLE", "acv");
    jqn_select_title_params();
    assert(s_bin_ea == JQN_BIN_EA);

    printf("  [PASS] test_desc_validation\n");
}

static void test_multithread_push_order(void)
{
    vm_base = s_guest_mem;
    test_setenv("ACV_JQ_NATIVE", "4");
    if (!getenv("ACV_JQ_NATIVE_SLEEP")) test_setenv("ACV_JQ_NATIVE_SLEEP", "1");
    test_setenv("ACV_JQ_NATIVE_DEPTH", "16");

    const unsigned N = 200;
    for (unsigned i = 0; i < N; i++) {
        uint8_t d[JQN_DESC_SIZE];
        make_valid_desc(d, i + 1u);
        int r;
        while ((r = acv_jqn_submit(d, JQN_DESC_SIZE)) == 2) {
            acv_jqn_wait_space(2000u);
        }
        assert(r == 1);
    }

    int spins = 0;
    while (acv_jqn_outstanding() > 0 && ++spins < 2000) {
        acv_jqn_wait_drained(5000u);
    }
    assert(acv_jqn_outstanding() == 0);
    assert(acv_jqn_wait_drained(1000u) == 1);
    assert(acv_jqn_wait_space(1000u) == 1);
    assert(s_order_count == N);
    assert(s_parked_seen == 1);
    assert(s_unparked_seen == 1);
    for (unsigned i = 0; i < N; i++) {
        assert(s_order_log[i] == i + 1u);
    }

    /* Non-runner SPURS context still serializes on s_alloc_lock so it cannot
     * race native workers on GETLLAR -> allocate -> PUTLLUC when the ring wraps,
     * and releases s_alloc_lock cleanly in acv_jqn_alloc_done(). */
    static spu_context other;
    spu_context_init(&other, 99);
    assert(__atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE) == 0);
    assert(acv_jqn_alloc_gate(&other) == 0);
    assert(__atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE) == 1);
    assert(acv_jqn_rsx_parked(&other) == 0);
    acv_jqn_alloc_done(&other);
    assert(__atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE) == 0);

    printf("  [PASS] test_multithread_push_order (%u jobs strictly ordered across 4 threads, wait_mode=%d)\n",
           N, jqn_wait_mode());
}

/* ===========================================================================
 * Issue #21 Regression Test: ACVD Mission 07-8 512 KB EdgeGeom Output Ring
 * (0xC0020080..0xC00A0000) + RSX Label 0x860 Across 4 SPURS jq_pm Workers
 * ===========================================================================*/
#define I21_RING_BASE  0xC0020080u
#define I21_RING_LIMIT 0xC00A0000u
#define I21_NUM_JOBS   320u
#define I21_SPURS_W    4u

/* Exact model of Sony EdgeGeom 0x08028 (edgeGeomAllocateOutputSpace). */
static int i21_ring_alloc_08028(uint32_t cur, uint32_t free_lbl, uint32_t alloc_sz,
                                uint32_t* out_start, uint32_t* out_new_cur)
{
    const uint32_t eff_free = (free_lbl == 0u) ? I21_RING_BASE : free_lbl;
    if (cur >= eff_free) {
        if (I21_RING_LIMIT - cur >= alloc_sz) {
            *out_start = cur;
            const uint32_t end = cur + alloc_sz;
            *out_new_cur = (end == I21_RING_LIMIT) ? I21_RING_BASE : end;
            return 1;
        }
        /* Wrap to base: requires eff_free strictly past [BASE, BASE + alloc_sz]. */
        if (eff_free > I21_RING_BASE + alloc_sz) {
            *out_start = I21_RING_BASE;
            *out_new_cur = I21_RING_BASE + alloc_sz;
            return 1;
        }
        return 0;
    }
    /* cur < eff_free: must leave at least 1 byte before eff_free so cur != free. */
    if (eff_free - cur > alloc_sz) {
        *out_start = cur;
        *out_new_cur = cur + alloc_sz;
        return 1;
    }
    return 0;
}

typedef struct {
    uint32_t hole_ea;
    uint32_t alloc_sz;
    int      culled;
    uint32_t start;
    uint32_t end_lbl;
    volatile int patched;
    volatile int drawn;
} I21Job;

static I21Job            s_i21_jobs[I21_NUM_JOBS];
static volatile unsigned s_i21_push_published = 0u;
static volatile unsigned s_i21_claim_idx = 0u;
static uint32_t          s_i21_ring_cur = I21_RING_BASE;
static volatile uint32_t s_i21_rsx_label_860 = 0u;
static unsigned          s_i21_last_alloc_job = 0u;
static int               s_i21_have_alloc = 0;
static volatile unsigned s_i21_overwrites = 0u;
static volatile int      s_i21_spurs_park_tested = 0;

static void i21_make_acvd_desc(uint8_t d[JQN_DESC_SIZE], uint32_t hole_ea)
{
    memset(d, 0, JQN_DESC_SIZE);
    jqn_put32(d + 0x04, JQN_ACVD_BIN_EA);
    d[0x08] = (uint8_t)((JQN_ACVD_BIN_SIZE >> 4) >> 8);
    d[0x09] = (uint8_t)((JQN_ACVD_BIN_SIZE >> 4) & 0xFFu);
    d[0x0A] = 0; d[0x0B] = 8;
    jqn_put32(d + 0x14, 256u);
    d[0x1C] = 0x02; d[0x1D] = 0x00;
    d[0x1E] = 0x00; d[0x1F] = 0x10;
    jqn_put32(d + 0x30, 64u);
    jqn_put32(d + 0x34, 0x20000u);
    jqn_put32(d + 0x74, hole_ea);
}

static void i21_spurs_worker_body(unsigned wid)
{
    /* Notice t_jqn_idx remains -1 (non-runner SPURS jq_pm worker thread!). */
    assert(t_jqn_idx == -1);
    spu_context* ctx = jqn_alloc_ctx();
    assert(ctx != NULL);
    memset(ctx, 0, sizeof(*ctx));
    spu_context_init(ctx, 100 + (int)wid);

    for (;;) {
        unsigned j = __atomic_load_n(&s_i21_claim_idx, __ATOMIC_ACQUIRE);
        if (j >= I21_NUM_JOBS) break;
        if (j >= __atomic_load_n(&s_i21_push_published, __ATOMIC_ACQUIRE)) {
            jqn_yield();
            continue;
        }
        if (!__atomic_compare_exchange_n(&s_i21_claim_idx, &j, j + 1u, 0,
                                         __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            continue;

        I21Job* job = &s_i21_jobs[j];
        /* Deliberately delay even-numbered jobs so Job K+1 races ahead of Job K
         * into 0x9B28 across ring wraps (the exact Mission 07-8 LOD0 trigger). */
        if ((j & 1u) == 0u) {
            for (int k = 0; k < 64; k++) JQN_PAUSE();
            jqn_yield();
        }

        if (!job->culled) {
            ctx->gpr[85]._u32[0] = job->hole_ea;
            assert(acv_jqn_alloc_gate(ctx) == 0);

            /* Inside s_alloc_lock: verify strict FIFO push-order across all non-culled jobs! */
            if (s_i21_have_alloc) {
                assert(j > s_i21_last_alloc_job);
            }
            s_i21_last_alloc_job = j;
            s_i21_have_alloc = 1;

            /* Verify acv_jqn_rsx_parked demand-sync handshake works on SPURS workers too! */
            if (j == 120u) {
                __atomic_store_n(&g_gcm_park_synced, job->hole_ea, __ATOMIC_RELEASE);
                __atomic_store_n(&g_gcm_park_ea, job->hole_ea, __ATOMIC_RELEASE);
                assert(acv_jqn_rsx_parked(ctx) == 1);
                __atomic_store_n(&g_gcm_park_ea, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_gcm_park_synced, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&s_i21_spurs_park_tested, 1, __ATOMIC_RELEASE);
            }

            uint32_t start = 0u, new_cur = 0u;
            while (!i21_ring_alloc_08028(
                       s_i21_ring_cur,
                       __atomic_load_n(&s_i21_rsx_label_860, __ATOMIC_ACQUIRE),
                       job->alloc_sz, &start, &new_cur)) {
                jqn_yield();
            }
            /* Check against EVERY earlier job whose output RSX has NOT drawn yet! */
            const uint32_t end = start + job->alloc_sz;
            for (unsigned p = 0u; p < j; p++) {
                if (s_i21_jobs[p].culled) continue;
                if (!__atomic_load_n(&s_i21_jobs[p].drawn, __ATOMIC_ACQUIRE)) {
                    const uint32_t ps = s_i21_jobs[p].start;
                    const uint32_t pe = ps + s_i21_jobs[p].alloc_sz;
                    if (start < pe && ps < end) {
                        __atomic_add_fetch(&s_i21_overwrites, 1u, __ATOMIC_RELAXED);
                    }
                }
            }
            job->start   = start;
            job->end_lbl = new_cur;
            s_i21_ring_cur = new_cur;
            acv_jqn_alloc_done(ctx);
        } else {
            job->start   = 0u;
            job->end_lbl = 0u;
        }

        /* Patch JTS hole so RSX consumer can advance past hole j, then run 0x0128 epilogue hook. */
        __atomic_store_n(&job->patched, 1, __ATOMIC_RELEASE);
        acv_jqn_ext_job_end(ctx, job->hole_ea);
    }
#ifdef _WIN32
    _aligned_free(ctx);
#else
    free(ctx);
#endif
}

static void i21_rsx_consumer_body(void)
{
    for (unsigned j = 0u; j < I21_NUM_JOBS; j++) {
        while (!__atomic_load_n(&s_i21_jobs[j].patched, __ATOMIC_ACQUIRE)) {
            jqn_yield();
        }
        /* RSX draws partition j's index/vertex slice and updates label 0x860 (0x1D74). */
        __atomic_store_n(&s_i21_jobs[j].drawn, 1, __ATOMIC_RELEASE);
        if (!s_i21_jobs[j].culled) {
            __atomic_store_n(&s_i21_rsx_label_860, s_i21_jobs[j].end_lbl, __ATOMIC_RELEASE);
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI i21_spurs_worker_entry(LPVOID arg)
{
    i21_spurs_worker_body((unsigned)(uintptr_t)arg);
    return 0;
}
static DWORD WINAPI i21_rsx_entry(LPVOID arg)
{
    (void)arg;
    i21_rsx_consumer_body();
    return 0;
}
#else
static void* i21_spurs_worker_entry(void* arg)
{
    i21_spurs_worker_body((unsigned)(uintptr_t)arg);
    return NULL;
}
static void* i21_rsx_entry(void* arg)
{
    (void)arg;
    i21_rsx_consumer_body();
    return NULL;
}
#endif

static void test_spurs_ext_fifo_ring_wrap_issue21(void)
{
    /* 1. Empirical BEFORE-fix proof: without SPURS push-order gating, Job K+1
     *    allocates pre-wrap [0xC009F800, 0xC009FC00) before Job K wraps to
     *    [0xC0020080, 0xC0021080). RSX executes Hole K (label=0xC0021080) then
     *    Hole K+1 (rewinding label=0xC009FC00!), tricking 0x08028 into treating
     *    undrawn [0xC0021080..0xC009FC00) Enemy AC LOD0 index buffers as free. */
    {
        uint32_t cur = 0xC009F800u, lbl = 0xC0060000u;
        uint32_t s_k1 = 0u, end_k1 = 0u, s_k = 0u, end_k = 0u, s_enemy = 0u, end_enemy = 0u;
        /* Out-of-order: Job K+1 (0x400) runs before Job K (0x1000) */
        assert(i21_ring_alloc_08028(cur, lbl, 0x400u, &s_k1, &end_k1) == 1);
        assert(s_k1 == 0xC009F800u && end_k1 == 0xC009FC00u);
        cur = end_k1;
        assert(i21_ring_alloc_08028(cur, lbl, 0x1000u, &s_k, &end_k) == 1);
        assert(s_k == I21_RING_BASE && end_k == I21_RING_BASE + 0x1000u);
        cur = end_k;
        /* Enemy AC LOD0 Main-Color-Pass index buffer allocated right after Job K */
        assert(i21_ring_alloc_08028(cur, lbl, 0x4000u, &s_enemy, &end_enemy) == 1);
        assert(s_enemy == I21_RING_BASE + 0x1000u);
        cur = end_enemy;
        /* RSX executes Hole K then Hole K+1 (before reaching Hole K+2 = Enemy AC!):
         * Hole K writes label=0xC0021080, then Hole K+1 REWINDS label to 0xC009FC00!
         * Subsequent jobs fill [0xC0025080..0xC009FC00) up to cur=0xC009FC00, and the
         * very next 16 KB job sees cur >= lbl and lbl (0xC009FC00) > BASE + 0x4000,
         * wrapping straight onto undrawn s_enemy [0xC0021080, 0xC0025080)! */
        lbl = end_k;   /* 0xC0021080 */
        lbl = end_k1;  /* REWOUND backwards across wrap to 0xC009FC00! */
        uint32_t s_clobber = 0u, c_after = 0u;
        assert(i21_ring_alloc_08028(0xC009FC00u, lbl, 0x4000u, &s_clobber, &c_after) == 1);
        assert(s_clobber == I21_RING_BASE);
        assert(s_clobber < end_enemy && s_enemy < s_clobber + 0x4000u);
    }

    /* 2. Empirical AFTER-fix multi-threaded 4-SPURS-worker stress test across
     *    320 ACVD partitions (> 1.5 MB = 3+ full wraps of 512 KB Edge ring),
     *    including 100%-culled jobs, duplicate EAGAIN retry pushes, and
     *    port_idle stale-ticket cleanup. */
    uint8_t orphan_desc[JQN_DESC_SIZE];
    i21_make_acvd_desc(orphan_desc, 0x20888800u);
    acv_jqn_ext_push(orphan_desc, JQN_DESC_SIZE, 1); /* simulated aborted push */

    for (unsigned j = 0u; j < I21_NUM_JOBS; j++) {
        s_i21_jobs[j].hole_ea  = 0x20400000u + j * 0x40u;
        s_i21_jobs[j].culled   = ((j % 7u) == 3u) ? 1 : 0; /* ~14% 100%-culled jobs skipping 0x9B28 */
        s_i21_jobs[j].alloc_sz = 0x1400u + ((j * 37u) & 0x1FF0u); /* 5 KB .. 13 KB per partition */
        s_i21_jobs[j].start    = 0u;
        s_i21_jobs[j].end_lbl  = 0u;
        s_i21_jobs[j].patched  = 0;
        s_i21_jobs[j].drawn    = 0;
    }

#ifdef _WIN32
    HANDLE th[I21_SPURS_W];
    for (unsigned w = 0u; w < I21_SPURS_W; w++) {
        th[w] = CreateThread(NULL, 0, i21_spurs_worker_entry, (LPVOID)(uintptr_t)w, 0, NULL);
        assert(th[w] != NULL);
    }
    HANDLE rsx_th = CreateThread(NULL, 0, i21_rsx_entry, NULL, 0, NULL);
    assert(rsx_th != NULL);
#else
    pthread_t th[I21_SPURS_W];
    for (unsigned w = 0u; w < I21_SPURS_W; w++) {
        assert(pthread_create(&th[w], NULL, i21_spurs_worker_entry, (void*)(uintptr_t)w) == 0);
    }
    pthread_t rsx_th;
    assert(pthread_create(&rsx_th, NULL, i21_rsx_entry, NULL) == 0);
#endif

    for (unsigned j = 0u; j < I21_NUM_JOBS; j++) {
        uint8_t d[JQN_DESC_SIZE];
        i21_make_acvd_desc(d, s_i21_jobs[j].hole_ea);
        /* First push (j == 0) arrives with port_idle=1, clearing orphan_desc cleanly! */
        acv_jqn_ext_push(d, JQN_DESC_SIZE, j == 0u ? 1 : 0);
        if ((j % 5u) == 2u) {
            /* Simulate EAGAIN retry of the exact same descriptor: must be idempotent! */
            acv_jqn_ext_push(d, JQN_DESC_SIZE, 0);
        }
        __atomic_store_n(&s_i21_push_published, j + 1u, __ATOMIC_RELEASE);
    }

#ifdef _WIN32
    WaitForMultipleObjects(I21_SPURS_W, th, TRUE, INFINITE);
    WaitForSingleObject(rsx_th, INFINITE);
    for (unsigned w = 0u; w < I21_SPURS_W; w++) CloseHandle(th[w]);
    CloseHandle(rsx_th);
#else
    for (unsigned w = 0u; w < I21_SPURS_W; w++) pthread_join(th[w], NULL);
    pthread_join(rsx_th, NULL);
#endif

    assert(__atomic_load_n(&s_i21_overwrites, __ATOMIC_ACQUIRE) == 0u);
    assert(__atomic_load_n(&s_i21_spurs_park_tested, __ATOMIC_ACQUIRE) == 1);
    assert(__atomic_load_n(&s_ext_alloc_next, __ATOMIC_ACQUIRE) ==
           __atomic_load_n(&s_ext_head, __ATOMIC_ACQUIRE));
    printf("  [PASS] test_spurs_ext_fifo_ring_wrap_issue21 (%u SPURS jobs across 3+ 512KB ring wraps, 0 overwrites)\n",
           I21_NUM_JOBS);
}

int main(void)
{
    printf("Running acv_jq_native unit tests...\n");
    test_desc_validation();
    test_multithread_push_order();
    test_spurs_ext_fifo_ring_wrap_issue21();
    printf("ALL ACV_JQ_NATIVE TESTS PASSED!\n");
    return 0;
}

/*
 * Armored Core: Verdict Day (BLUS31194 01.02) - native SPU hooks for Dantelion2
 * HighGraphics ring consumer (spu_0000_at_01B87900.elf, FNV 0xA22FC368570C4378)
 * and FMOD Ex SPURS mixer (spu_0003_at_01BA7A00.elf, FNV 0xECC4343A7E01369A).
 *
 * Wired via spu_lifter.py:
 *   --bi-switch 0x5548=0x554C:43 --bi-switch 0x9390=0x9394:16
 *   --bi-switch 0x11AD8=0x11ADC:4 --bi-switch 0x12680=0x12684:4
 *   --native-hook 0xA6D8=spu_hook_put_wait
 *   --native-hook 0xA848=acv_hook_get_wait
 *   --native-hook 0x13110=acv_hook_jq_push
 *   --native-hook 0x13360=acv_hook_jq_trysync
 *   --native-block 0x5420-0x5524=acv_hook_ring_fetch
 *   --native-block 0x56E8-0x56F8=acv_hook_ring_post
 *
 * Game-specific addresses live here in port/ so ps3recomp/ stays game-agnostic.
 *
 * Live knobs (for A/B and self-checking):
 *   ACV_NATIVE_GET=0|1         (default 1) 0xA6F0 GET-and-wait entry hook
 *   ACV_NATIVE_RING=0|1|2      (default 1) 0x5420-0x5524 fetch block; 2 reads control line every cmd
 *   ACV_NATIVE_LOOP=0|1|2      (default 1) tight native loop for 14 simple ring cmds (90.5% of traffic);
 *                                          2 checks shadow LS vs lifted execution on every N-th cmd
 *   ACV_NATIVE_LOOP_EVERY=<n>  (default 64) check cadence when ACV_NATIVE_LOOP=2
 *   ACV_RING_PUT_EVERY=<n>     (default 16) defer tag-9 state PUT every n cmds inside acv_ring_loop
 *   ACV_RING_GET_SKIP=0|1|2    (default 1) skip redundant 128B command block GETs; 2 prints stats
 *   ACV_RING_WAIT=<n>          (default 16) pause cap on empty-ring poll before lifted GETLLAR wait
 *   ACV_NATIVE_POST=0|1|2      (default 1) 0x56E8-0x56F8 post block (0x37B0 fast path); 2 checks vs lifted
 *   ACV_JQ_BACKOFF=0|1         (default 1) read-only EAGAIN backoff on 0x131E0/0x12F90 JobQueue spin
 *   ACV_RING_HIST=<n>          (default 0) print ring command histogram every n commands
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef PS3_GAME_FREESTANDING
#include <time.h>
#ifndef _WIN32
#include <sched.h>
#else
#include <windows.h>
#endif
#define ACV_HOOK_MALLOC(sz) malloc(sz)
#else
void acv_host_yield(void);
uint64_t acv_host_mono_ms(void);
void* acv_host_malloc(size_t sz);
#define ACV_HOOK_MALLOC(sz) acv_host_malloc(sz)
#endif
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_coherency.h"

/* Per-thread hook state. Under PS3_GAME_FREESTANDING, each struct is kept
 * behind an 8-byte SPU_THREAD_LOCAL pointer lazily allocated via host malloc
 * so overedv_game.so's PT_TLS stays tiny (< 512 B) with zero shared mutable state. */
#if defined(__GNUC__) || defined(__clang__)
#define ACV_MAYBE_UNUSED __attribute__((unused))
#else
#define ACV_MAYBE_UNUSED
#endif
#ifdef PS3_GAME_FREESTANDING
#define ACV_DEF_TLS(type, var, getter)                                  \
    static SPU_THREAD_LOCAL type* s_ptr_##var = 0;                      \
    ACV_NOINLINE type* getter##_alloc(void) {                           \
        type* p = (type*)ACV_HOOK_MALLOC(sizeof(type));                 \
        if (p) memset(p, 0, sizeof(type));                              \
        s_ptr_##var = p;                                                \
        return p;                                                       \
    }                                                                   \
    static ACV_MAYBE_UNUSED inline type* getter##_peek(void) { return s_ptr_##var; } \
    static ACV_MAYBE_UNUSED inline type* getter(void) {                 \
        type* p = s_ptr_##var;                                          \
        return p ? p : getter##_alloc();                                \
    }
#else
#define ACV_DEF_TLS(type, var, getter)                                  \
    static SPU_THREAD_LOCAL type var;                                   \
    static ACV_MAYBE_UNUSED inline type* getter##_peek(void) { return &var; } \
    static ACV_MAYBE_UNUSED inline type* getter(void) { return &var; }
#endif

extern uint8_t* vm_base;
extern int g_spu_ch_diag;
extern unsigned g_spu_ch_diag_gen;
extern volatile int g_spu_goto_slow;
extern volatile int g_yz_lockstep_on;
extern void* volatile g_pm_flow_ctx;

u128 spu_rdch(spu_context* ctx, uint32_t channel);
void spu_wrch_word(spu_context* ctx, uint32_t channel, uint32_t value);
void spu_wrch_xfer_wait(spu_context* ctx, uint32_t cmd, uint32_t mode);
int  spu_llar_noop_commit(spu_context* ctx, uint32_t lsa, uint32_t ea);

#define ACV_SEG_LS    0x16860u   /* FIFO segment struct; +0xB0 (0x16910) = next output cur */
#define ACV_CUR_LS    0x16910u
#define ACV_DESC_LS   0x16950u   /* local RSX buffer descriptor {base, limit, cur, 0} */
#define ACV_STPTR_LS  0x16960u   /* word 0: state_base in LS */
#define ACV_DTPTR_LS  0x16970u   /* word 0: dirty_base in LS */
#define ACV_STATE_LS  0x16980u   /* word 0: get; word 3: state home EAL */
#define ACV_LINE_LS   0x16A00u   /* control line copy (GETLLAR target): word 0 = put, word 3 = line EAL */
#define ACV_CMD_LS    0x16AF0u   /* active 16-byte ring command */
#define ACV_BUF_LS    0x16B00u   /* 128-byte command block fetch buffer (r87 in ACVD) */
#define ACV_DONE_LS   0x16B80u   /* non-zero exits ring loop */
#define ACV_POST_END  0x056F8u   /* loop test after brsl 0x37B0 */
#define ACV_LUT7_LS   0x16180u   /* cmd 7 dirty-bit lookup table */
#define ACV_STATE_SZ  12608u     /* state buffer size zeroed at 0x5310 */

#if defined(_MSC_VER)
#define ACV_INLINE   static __forceinline
#define ACV_NOINLINE static __declspec(noinline)
#else
#define ACV_INLINE   static inline __attribute__((always_inline))
#define ACV_NOINLINE static __attribute__((noinline))
#endif

#if defined(__x86_64__) || defined(__i386__)
#define ACV_PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define ACV_PAUSE() __asm__ __volatile__("yield" ::: "memory")
#else
#define ACV_PAUSE() ((void)0)
#endif

#ifdef PS3_GAME_FREESTANDING
#define ACV_YIELD() acv_host_yield()
#elif defined(_WIN32)
#define ACV_YIELD() SwitchToThread()
#else
#define ACV_YIELD() sched_yield()
#endif

static inline uint32_t acv_be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static inline void acv_put_be32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

ACV_INLINE void acv_ls_put128(uint8_t* ls, uint32_t lsa, u128 v)
{
    uint8_t* p = ls + (lsa & (SPU_LS_MASK & ~0xFu));
    const uint32_t w0 = SPU_BSWAP32(v._u32[0]), w1 = SPU_BSWAP32(v._u32[1]);
    const uint32_t w2 = SPU_BSWAP32(v._u32[2]), w3 = SPU_BSWAP32(v._u32[3]);
    memcpy(p, &w0, 4); memcpy(p + 4, &w1, 4);
    memcpy(p + 8, &w2, 4); memcpy(p + 12, &w3, 4);
}

ACV_INLINE u128 acv_ls_get128(const uint8_t* ls, uint32_t lsa)
{
    const uint8_t* p = ls + (lsa & (SPU_LS_MASK & ~0xFu));
    uint32_t w0, w1, w2, w3;
    memcpy(&w0, p, 4); memcpy(&w1, p + 4, 4);
    memcpy(&w2, p + 8, 4); memcpy(&w3, p + 12, 4);
    u128 v;
    v._u32[0] = SPU_BSWAP32(w0); v._u32[1] = SPU_BSWAP32(w1);
    v._u32[2] = SPU_BSWAP32(w2); v._u32[3] = SPU_BSWAP32(w3);
    return v;
}

static int acv_xfer_wait_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("SPU_XFER_WAIT", 1));
    return on;
}

/* ===========================================================================
 * 1. acv_hook_get_wait (0xA6F0) -- GET and wait on tag 0
 * ===========================================================================*/
static int acv_native_get_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_NATIVE_GET", 1));
    return on;
}

int acv_hook_get_wait(spu_context* ctx)
{
    if (!acv_native_get_on()) return 0;
    if (g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag) return 0;
    u128* r = ctx->gpr;
    const uint32_t lsa = r[3]._u32[0];
    const uint32_t eah = r[4]._u32[0], eal = r[4]._u32[1];
    const uint32_t size = r[5]._u32[0];
    if (size < 16u || size > 16384u || ((lsa | eal | size) & 15u)) return 0;
    const uint32_t sp = r[1]._u32[0];
    spu_ls_write128(ctx, sp + 0x10u, r[0]);
    spu_ls_write128(ctx, sp - 0x20u, r[1]);
    ctx->mfc_lsa = lsa;
    ctx->mfc_eah = eah;
    ctx->mfc_eal = eal;
    ctx->mfc_size = size;
    ctx->mfc_tag = 0;
    ctx->mfc_tag_mask = 1;
    if (acv_xfer_wait_on()) {
        spu_wrch_xfer_wait(ctx, 64u, 1u);
    } else {
        spu_wrch_word(ctx, MFC_Cmd, 64u);
        spu_wrch_word(ctx, MFC_WrTagUpdate, 1u);
    }
    r[3] = spu_make_preferred_u32(ctx->mfc_tag_status);
    return 1;
}

/* ===========================================================================
 * 2. JobQueue Port2 read-only EAGAIN backoff hooks (0x131E0 & 0x12F90)
 *
 * When the 4 EdgeGeometry SPURS workers saturate the JobQueue, SPU_0001 loops
 * at 0xB6C0..0xB718 calling 0x131E0 (cellSpursJobQueuePort2TrySync) and
 * 0x12F90 (cellSpursJobQueuePort2PushJob2) with zero backoff. Every EAGAIN
 * iteration of 0x131E0 issues TWO modifying PUTLLCs (lock=1, lock=0) on the
 * Port2 header cache line, triggering ppu_resv_line_break (scanning all PPU
 * contexts) and spu_coh_notify_write_except (killing the EdgeGeometry workers'
 * GETLLAR reservations).
 *
 * These hooks perform a read-only atomic peek first: when the queue is full or
 * sem_count < want (guaranteed EAGAIN, no error flags set), they wait politely
 * on read-only loads and return 0x80410A01 (EAGAIN) without touching the lock
 * line. The moment the queue opens up (or any non-EAGAIN condition holds),
 * they return 0 so the real lifted Sony JobQueue code executes unmodified.
 * ===========================================================================*/
static int acv_jq_backoff_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_JQ_BACKOFF", 1));
    return on;
}

/* ACV_JQ_NATIVE=<threads> (experiment, acv_jq_native.c): geometry jobs run on host threads
 * and never enter the JobQueue. */
int acv_jqn_submit(const uint8_t* desc, uint32_t size);
int acv_jqn_outstanding(void);
/* Sleep until the native queue has room / is empty, or usec have passed. 1 = it is. A feeder
 * that spins on a full queue takes a core from the jobs it is waiting for: on a 4-core
 * Steam Deck that spin was half a core. */
int acv_jqn_wait_space(unsigned usec);
int acv_jqn_wait_drained(unsigned usec);
static int acv_jq_native_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_JQ_NATIVE", 0) > 0);
    return on;
}

static inline int acv_jq_trysync_would_eagain(const uint8_t* p)
{
    const uint32_t w0 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x00u), __ATOMIC_ACQUIRE));
    const uint32_t w4 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x10u), __ATOMIC_ACQUIRE));
    const uint8_t  b6 = __atomic_load_n(p + 0x16u, __ATOMIC_ACQUIRE);
    if (b6 != 0u) return 0;                  /* lock held -> 0x80410A0A BUSY */
    if (w0 & 0x80000000u) return 0;          /* flag set  -> 0x80410A0A BUSY */
    if (w4 > 0x0FFFFFFFu) return 0;          /* invalid   -> 0x80410A02 INVAL */
    const int32_t sem = ((int32_t)(w0 << 3)) >> 3;
    return sem < (int32_t)w4;
}

int acv_hook_jq_trysync(spu_context* ctx)
{
    /* Native jobs are part of what the caller is waiting for, and Sony's TrySync below cannot
     * see them, so this comes before every other way out of the hook. */
    if (acv_jq_native_on() && acv_jqn_outstanding() > 0) {
        for (int k = 0; k < 64 && acv_jqn_outstanding() > 0; k++) ACV_PAUSE();
        if (acv_jqn_outstanding() > 0 && !acv_jqn_wait_drained(4000u)) {
            ctx->gpr[3] = spu_splat_u32(0x80410A01u);
            return 1;
        }
    }
    if (!acv_jq_backoff_on() || !vm_base) return 0;
    if (g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag || g_yz_lockstep_on) return 0;
    const uint32_t eah = ctx->gpr[3]._u32[0], eal = ctx->gpr[3]._u32[1];
    if (eah != 0u || eal < 0x10000u || (eal & 127u) != 0u) return 0;
    if (!spu_coh_is_reserved(eal)) return 0; /* guarantees line is committed & live */

    const uint8_t* p = vm_base + eal;
    if (!acv_jq_trysync_would_eagain(p)) return 0;

    /* ACV_JQ_EVWAIT=1: an event already pending on entry stays pending while we wait, so only
     * a new one ends the wait. The ring consumer sits here with SPU_EVENT_LR raised for the
     * whole of a busy scene, which otherwise turns this wait into a 600k/s poll. */
    static int evwait = -1;
    PS3_KNOB(evwait, ps3_env_int("ACV_JQ_EVWAIT", 0));
    const uint32_t ev0 = evwait ? (ctx->event_status & ctx->event_mask) : 0u;
    unsigned spin = 16u;
    for (int i = 0; i < 64; i++) {
        for (unsigned k = 0; k < spin; k++) ACV_PAUSE();
        if (!acv_jq_trysync_would_eagain(p)) return 0; /* ready! run lifted 0x131E0 */
        if (g_spu_goto_slow || g_yz_lockstep_on || ((ctx->event_status & ctx->event_mask) & ~ev0))
            return 0;
        if (spin < 256u) spin <<= 1;
        else if ((i & 7) == 7) ACV_YIELD();
    }
    ctx->gpr[3] = spu_splat_u32(0x80410A01u);
    return 1;
}

static inline int acv_jq_push_would_eagain(const uint8_t* p, uint32_t size)
{
    const uint32_t w4 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x10u), __ATOMIC_ACQUIRE));
    const uint32_t w5 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x14u), __ATOMIC_ACQUIRE));
    const uint32_t w6 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x18u), __ATOMIC_ACQUIRE));
    const uint32_t w7 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x1Cu), __ATOMIC_ACQUIRE));
    const uint16_t head = (uint16_t)(w5 >> 16);
    const uint8_t  lock = (uint8_t)((w5 >> 8) & 0xFFu);
    const uint16_t tail = (uint16_t)(w7 >> 16);
    const uint16_t max_sz = (uint16_t)(w7 & 0xFFFFu);
    if (w6 == 0u) return 0;                  /* closed -> 0x80410A09 */
    if (size > (uint32_t)max_sz) return 0;   /* inval  -> 0x80410A02 */
    if (lock != 0u) return 0;                /* busy   -> 0x80410A0A */
    if (w4 > 0x0FFFFFFEu) return 0;          /* busy   -> 0x80410A0A */
    return head == tail;                     /* full   -> 0x80410A01 EAGAIN */
}

static inline int acv_jq_port_accepts_native(const uint8_t* p, uint32_t size)
{
    const uint32_t w4 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x10u), __ATOMIC_ACQUIRE));
    const uint32_t w5 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x14u), __ATOMIC_ACQUIRE));
    const uint32_t w6 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x18u), __ATOMIC_ACQUIRE));
    const uint32_t w7 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x1Cu), __ATOMIC_ACQUIRE));
    const uint8_t  lock = (uint8_t)((w5 >> 8) & 0xFFu);
    const uint16_t max_sz = (uint16_t)(w7 & 0xFFFFu);
    if (w6 == 0u) return 0;                  /* closed -> 0x80410A09 */
    if (size > (uint32_t)max_sz) return 0;   /* inval  -> 0x80410A02 */
    if (lock != 0u) return 0;                /* busy   -> 0x80410A0A */
    if (w4 > 0x0FFFFFFEu) return 0;          /* busy   -> 0x80410A0A */
    return 1;
}

int acv_hook_jq_push(spu_context* ctx)
{
    if (!acv_jq_backoff_on() || !vm_base) return 0;
    if (g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag || g_yz_lockstep_on) return 0;
    const u128* r = ctx->gpr;
    const uint32_t eah = r[3]._u32[0], eal = r[3]._u32[1];
    const uint32_t job_ls = r[4]._u32[0], size = r[5]._u32[0];
    const uint32_t tag = r[6]._u32[0], dma_tag = r[7]._u32[0];
    if (eah != 0u || eal < 0x10000u || (eal & 127u) != 0u) return 0;
    if (job_ls == 0u || (job_ls & 15u) != 0u) return 0;
    if ((size != 64u && (size & 127u) != 0u) || size > 1023u) return 0;
    if (tag > 15u || dma_tag > 31u) return 0;
    if (acv_jq_native_on() && size == 256u && job_ls <= SPU_LS_SIZE - 256u &&
        eal <= 0xDFFFFF00u && acv_jq_port_accepts_native(vm_base + eal, size)) {
        /* 1 = taken, 2 = the native queue is at its depth: wait a little, as below, then EAGAIN. */
        int r = acv_jqn_submit(ctx->ls + job_ls, size);
        if (r == 2) {
            for (int k = 0; k < 64; k++) ACV_PAUSE();
            r = acv_jqn_submit(ctx->ls + job_ls, size);
            if (r == 2 && acv_jqn_wait_space(500u)) r = acv_jqn_submit(ctx->ls + job_ls, size);
        }
        if (r) {
            ctx->gpr[3] = spu_splat_u32(r == 1 ? 0u : 0x80410A01u);
            return 1;
        }
    }
    if (!spu_coh_is_reserved(eal)) return 0;

    const uint8_t* p = vm_base + eal;
    if (!acv_jq_push_would_eagain(p, size)) return 0;

    unsigned spin = 16u;
    for (int i = 0; i < 64; i++) {
        for (unsigned k = 0; k < spin; k++) ACV_PAUSE();
        if (!acv_jq_push_would_eagain(p, size)) return 0; /* space opened! run lifted 0x12F90 */
        if (g_spu_goto_slow || g_yz_lockstep_on || (ctx->event_status & ctx->event_mask))
            return 0;
        if (spin < 256u) spin <<= 1;
        else if ((i & 7) == 7) ACV_YIELD();
    }
    ctx->gpr[3] = spu_splat_u32(0x80410A01u);
    return 1;
}

/* ===========================================================================
 * 3. acv_hook_ring_post (0x56E8-0x56F8) -- fast path of 0x37B0
 * ===========================================================================*/
static int acv_native_post_mode(void)
{
    static int mode = -1;
    PS3_KNOB(mode, ps3_env_int("ACV_NATIVE_POST", 1));
    return mode;
}

typedef struct acv_post_rec {
    int pending;
    int bad;
    uint32_t sp;
    int32_t image_id;
    u128 cur_qw;
    u128 link;
    u128 r2, r3, r4, r5, r6, r7, r8;
    u128 keep[27]; /* r80..r106 */
    unsigned long long checked, mismatches, prints;
} acv_post_rec;

static volatile int g_acv_post_checking = 0;
ACV_DEF_TLS(acv_post_rec, t_acv_post, acv_post_tls)

ACV_NOINLINE void acv_ring_post_check(spu_context* ctx)
{
    acv_post_rec* p = acv_post_tls_peek();
    if (!p || !p->pending) return;
    p->pending = 0;
    if ((uint32_t)(ctx->pc & SPU_LS_MASK) != ACV_POST_END) return;
    const u128* r = ctx->gpr;
    const u128 got_cur = spu_ls_read128(ctx, ACV_CUR_LS);
    const u128 got_link = spu_ls_read128(ctx, p->sp + 0x10u);
    int diff = 0;
    const char* why = NULL;
    if (memcmp(&got_cur, &p->cur_qw, 16) != 0) { diff = 1; why = "LS[0x16910]"; }
    else if (memcmp(&got_link, &p->link, 16) != 0) { diff = 1; why = "LS[sp+0x10]"; }
    else if (memcmp(&r[0], &p->link, 16) != 0) { diff = 1; why = "r0"; }
    else if (memcmp(&r[2], &p->r2, 16) != 0) { diff = 1; why = "r2"; }
    else if (memcmp(&r[3], &p->r3, 16) != 0) { diff = 1; why = "r3"; }
    else if (memcmp(&r[4], &p->r4, 16) != 0) { diff = 1; why = "r4"; }
    else if (memcmp(&r[5], &p->r5, 16) != 0) { diff = 1; why = "r5"; }
    else if (memcmp(&r[6], &p->r6, 16) != 0) { diff = 1; why = "r6"; }
    else if (memcmp(&r[7], &p->r7, 16) != 0) { diff = 1; why = "r7"; }
    else if (memcmp(&r[8], &p->r8, 16) != 0) { diff = 1; why = "r8"; }
    else if ((int32_t)ctx->image_id != p->image_id) { diff = 1; why = "image_id"; }
    else {
        for (int k = 0; k < 27; k++) {
            if (memcmp(&r[80 + k], &p->keep[k], 16) != 0) { diff = 1; why = "r80..106"; break; }
        }
    }
    p->checked++;
    if (diff) {
        p->mismatches++;
        p->bad = 1;
        if (p->prints++ < 8) {
            fprintf(stderr, "[acv-post] spu=%u MISMATCH (%s) after %llu checks -- disabling on this thread\n",
                    ctx->spu_id, why, p->checked);
            fflush(stderr);
        }
    } else if ((p->checked & (p->checked - 1)) == 0 && p->checked >= 1024) {
        fprintf(stderr, "[acv-post] spu=%u check: %llu compared, %llu mismatches\n",
                ctx->spu_id, p->checked, p->mismatches);
        fflush(stderr);
    }
}

ACV_INLINE void acv_ring_post_apply(spu_context* ctx, uint32_t sp, u128 d, u128 r5, int32_t img)
{
    u128* r = ctx->gpr;
    const u128 r2 = spu_rotqbyi(d, 4);
    const u128 r6 = spu_rotqbyi(d, 8);
    const u128 link = spu_link(ACV_POST_END);
    acv_ls_put128(ctx->ls, ACV_CUR_LS, r6);
    acv_ls_put128(ctx->ls, sp + 0x10u, link);
    r[0] = link;
    r[2] = r2;
    r[3] = spu_ila(ACV_DESC_LS + 4u);
    r[4] = spu_clgt(r2, r6);
    r[5] = r5;
    r[6] = r6;
    r[7] = d;
    r[8] = d;
    ctx->pc = ACV_POST_END;
    ctx->drain_ret_pc = 0;
    ctx->image_id = img;
}

int acv_hook_ring_post(spu_context* ctx)
{
    const int mode = acv_native_post_mode();
    acv_post_rec* post_peek = acv_post_tls_peek();
    if (!mode || (post_peek && post_peek->bad)) return 0;
    if (g_spu_ls_dbg) return 0;
    u128* r = ctx->gpr;
    const uint32_t sp = r[1]._u32[0];
    if ((sp & 15u) || sp < 0x200u || sp > SPU_LS_SIZE - 0x20u) return 0;
    if (sp - 0x1F0u < ACV_DESC_LS + 16u && sp + 0x20u > ACV_SEG_LS) return 0;

    const u128 d = spu_ls_read128(ctx, ACV_DESC_LS);
    const u128 r5 = spu_andi(r[5], 255);
    if (!(d._u32[1] > d._u32[2])) return 0;
    if (r5._u32[0] == 39u) return 0;

    const int32_t img = ctx->module_img_a00 ? ctx->module_img_a00 : (int32_t)ctx->image_id;

    if (__builtin_expect(mode == 2, 0)) {
        g_acv_post_checking = 1;
        acv_post_rec* p = acv_post_tls();
        if (!p) return 0;
        const u128 r2 = spu_rotqbyi(d, 4);
        const u128 r6 = spu_rotqbyi(d, 8);
        p->sp = sp;
        p->image_id = img;
        p->cur_qw = r6;
        p->link = spu_link(ACV_POST_END);
        p->r2 = r2; p->r3 = spu_ila(ACV_DESC_LS + 4u); p->r4 = spu_clgt(r2, r6); p->r5 = r5;
        p->r6 = r6; p->r7 = d; p->r8 = d;
        for (int k = 0; k < 27; k++) p->keep[k] = r[80 + k];
        p->pending = 1;
        return 0;
    }

    acv_ring_post_apply(ctx, sp, d, r5, img);
    return 1;
}

/* ===========================================================================
 * 4. acv_hook_ring_fetch (0x5420-0x5524) + acv_ring_loop (14 simple cmds)
 * ===========================================================================*/
static int acv_native_ring_mode(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_NATIVE_RING", 1));
    return on;
}

static int acv_native_loop_mode(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_NATIVE_LOOP", 1));
    return on;
}

static unsigned acv_native_loop_every(void)
{
    static int n = -1;
    PS3_KNOB(n, ps3_env_int("ACV_NATIVE_LOOP_EVERY", 64));
    return n > 0 ? (unsigned)n : 1u;
}

static int acv_ring_put_every(void)
{
    static int n = -1;
    PS3_KNOB(n, ps3_env_int("ACV_RING_PUT_EVERY", 16));
    return n;
}

static int acv_ring_get_skip_mode(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_RING_GET_SKIP", 1));
    return on;
}

static int acv_ring_wait_spin(void)
{
    static int n = -1;
    PS3_KNOB(n, ps3_env_int("ACV_RING_WAIT", 16));
    return n;
}

typedef struct acv_get_memo {
    const spu_context* ctx;
    uint32_t ea, lsa;
    uint32_t put;
    uint32_t last_get;
    u128 q[8];
    unsigned long long n, skipped;
} acv_get_memo;
ACV_DEF_TLS(acv_get_memo, t_acv_get, acv_get_tls)

ACV_NOINLINE void acv_get_stats(const spu_context* ctx)
{
    acv_get_memo* m = acv_get_tls_peek();
    if (!m || !m->n) return;
    fprintf(stderr, "[acv-ring-get] spu=%u %llu fetches, %llu GETs skipped (%.1f%%)\n",
            ctx->spu_id, m->n, m->skipped,
            100.0 * (double)m->skipped / (double)m->n);
    fflush(stderr);
}

/* Histogram (ACV_RING_HIST=<n>) */
static int g_acv_ring_hist = 0;
static unsigned g_acv_ring_hist_gen = ~0u;
static unsigned g_acv_ring_hist_epoch = 0;

ACV_NOINLINE int acv_ring_hist_load(void)
{
    const unsigned gen = ps3_env_gen;
    int n = ps3_env_int("ACV_RING_HIST", 0);
    if (n < 0) n = 0;
    if (n && n != g_acv_ring_hist) g_acv_ring_hist_epoch++;
    g_acv_ring_hist = n;
    g_acv_ring_hist_gen = gen;
    return n;
}

typedef struct acv_hist_state {
    unsigned epoch;
    int armed;
    uint64_t t0_ms, interval, cmds, fallbacks;
    uint32_t cmd[256];
} acv_hist_state;
ACV_DEF_TLS(acv_hist_state, t_acv_hist, acv_hist_tls)

static uint64_t acv_ms(void)
{
#ifdef PS3_GAME_FREESTANDING
    return acv_host_mono_ms();
#else
    struct timespec ts;
#ifdef _WIN32
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

ACV_NOINLINE void acv_ring_hist_count(spu_context* ctx, int took)
{
    if (g_acv_ring_hist_gen != ps3_env_gen) acv_ring_hist_load();
    const int n = g_acv_ring_hist;
    if (!n) return;
    acv_hist_state* t = acv_hist_tls();
    if (!t) return;
    if (t->epoch != g_acv_ring_hist_epoch) {
        memset(t, 0, sizeof *t);
        t->epoch = g_acv_ring_hist_epoch;
    }
    if (!took) { t->fallbacks++; return; }
    const uint32_t w0 = acv_be32(ctx->ls + ACV_CMD_LS);
    t->cmd[w0 & 255u]++;
    if (!t->armed) {
        t->armed = 1;
        t->t0_ms = acv_ms();
    }
    if (++t->cmds >= (uint64_t)n) {
        const uint64_t now = acv_ms(), ms = now - t->t0_ms;
        const unsigned long long iv = (unsigned long long)++t->interval;
        const double per_s = ms ? (double)(t->cmds + t->fallbacks) * 1000.0 / (double)ms : 0.0;
        fprintf(stderr, "[acv-ring-hist] spu=%u #%llu: %llu taken + %llu fallbacks in %llu ms (%.0f/s)\n"
                        "[acv-ring-hist] spu=%u #%llu cmd",
                ctx->spu_id, iv, (unsigned long long)t->cmds, (unsigned long long)t->fallbacks,
                (unsigned long long)ms, per_s, ctx->spu_id, iv);
        for (int c = 0; c < 256; c++) {
            if (t->cmd[c]) fprintf(stderr, " %d:%u", c, t->cmd[c]);
        }
        fputc('\n', stderr);
        fflush(stderr);
        t->cmds = t->fallbacks = 0;
        memset(t->cmd, 0, sizeof t->cmd);
        t->t0_ms = now;
    }
}

/* Deferred tag-9 state PUT helper. */
typedef struct acv_state_pend {
    int dirty;
    int count;
    uint32_t eal;
} acv_state_pend;

ACV_INLINE void acv_state_put_now(spu_context* ctx, uint32_t state_eal, int do_wait)
{
    ctx->mfc_tag_mask = 512;
    if (do_wait) {
        spu_wrch_word(ctx, MFC_WrTagUpdate, 2u);
    } else if (ctx->event_mask & 1u) {
        spu_wrch_word(ctx, MFC_WrTagUpdate, 2u);
    } else {
        ctx->mfc_tag_status = 512;
    }
    ctx->mfc_lsa = ACV_STATE_LS;
    ctx->mfc_eal = state_eal;
    ctx->mfc_size = 16;
    ctx->mfc_tag = 9;
    spu_wrch_word(ctx, MFC_Cmd, 32u);
}

ACV_INLINE void acv_state_put_flush(spu_context* ctx, acv_state_pend* pend)
{
    if (pend->dirty) {
        acv_state_put_now(ctx, pend->eal, 1);
        pend->dirty = 0;
        pend->count = 0;
    }
}

ACV_INLINE int acv_loop_yield(const spu_context* ctx, unsigned gen)
{
    return g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx != NULL ||
           g_spu_ls_dbg != 0 || ps3_env_gen != gen ||
           (ctx->int_enable && (__atomic_load_n(&ctx->event_status, __ATOMIC_RELAXED) & ctx->event_mask));
}

/* Short poll on empty ring before handing off to lifted GETLLAR/event wait. */
ACV_NOINLINE int acv_ring_wait_put(spu_context* ctx, acv_state_pend* pend, uint32_t line_ea, uint32_t get)
{
    const int most = acv_ring_wait_spin();
    if (most <= 0) return 0;
    const unsigned gen = ps3_env_gen;
    if (pend) acv_state_put_flush(ctx, pend);
    const uint32_t* put_ptr = (const uint32_t*)(vm_base + line_ea);
    unsigned spin = 1;
    for (int i = 0; i < 64; i++) {
        for (unsigned k = 0; k < spin; k++) ACV_PAUSE();
        if (__builtin_bswap32(__atomic_load_n(put_ptr, __ATOMIC_ACQUIRE)) != get) return 1;
        if (acv_loop_yield(ctx, gen)) return 0;
        spin = spin * 2u < (unsigned)most ? spin * 2u : (unsigned)most;
    }
    return 0;
}

typedef struct acv_fetched {
    u128 old_line, state, line, r77, r79, r75;
    uint32_t tag9_status;
} acv_fetched;

ACV_INLINE void acv_ring_fetch_regs(spu_context* ctx, const acv_fetched* f)
{
    u128* r = ctx->gpr;
    const u128 r54 = spu_rotqbyi(f->old_line, 8);
    const u128 r11 = spu_rotqbyi(f->line, 8);
    const u128 r78 = spu_cwd(r[1], 0);
    const u128 r76 = spu_ai(f->r77, 16);
    const u128 r71 = spu_rotqbyi(f->r75, 8);
    const u128 r70 = spu_shlqbyi(r71, 4);
    r[56] = spu_il(1024);
    r[55] = f->old_line;
    r[52] = spu_il(208);
    r[7]  = spu_il(208);
    r[54] = r54;
    r[53] = spu_shlqbyi(r54, 4);
    r[5]  = f->line;
    r[61] = f->state;
    r[59] = spu_ceq(f->line, f->state);
    r[8]  = spu_il(180);
    r[11] = r11;
    r[14] = r[87];
    r[13] = spu_il(128);
    r[3]  = spu_splat_u32(0);
    r[82] = spu_il(1);
    r[78] = r78;
    r[73] = spu_il(2);
    r[9]  = spu_shlqbyi(r11, 4);
    r[74] = spu_il(512);
    r[83] = r[85];
    r[69] = spu_il(16);
    r[68] = spu_il(9);
    r[67] = spu_il(32);
    r[6]  = f->state;
    r[10] = spu_andi(f->state, -128);
    r[81] = spu_andi(f->state, 127);
    r[77] = f->r77;
    r[79] = f->r79;
    r[76] = r76;
    r[75] = f->r75;
    r[2]  = spu_make_preferred_u32(f->tag9_status);
    r[72] = f->r75;
    r[71] = r71;
    r[70] = r70;
}

/* Takes one command from the ring into LS[ACV_CMD_LS] and advances LS[ACV_STATE_LS].get += 16.
 * When `pend != NULL`, defers the tag-9 state PUT into `*pend`; otherwise issues it immediately. */
ACV_INLINE int acv_ring_fetch_take(spu_context* ctx, acv_fetched* f, int lazy, acv_state_pend* pend)
{
    const int mode = acv_native_ring_mode();
    if (!mode || !vm_base) return 0;
    if (g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag) return 0;
    u128* r = ctx->gpr;
    if (r[84]._u32[0] != ACV_LINE_LS || r[85]._u32[0] != ACV_STATE_LS) return 0;
    if (ctx->mfc_eah != 0) return 0;

    const u128 old_line = acv_ls_get128(ctx->ls, ACV_LINE_LS);
    const u128 state = acv_ls_get128(ctx->ls, ACV_STATE_LS);
    const uint32_t line_ea = old_line._u32[3] & ~127u;
    if (line_ea < 0x10000u || line_ea > 0xDFFFFF80u) return 0;

    const int known = (mode == 1) && (old_line._u32[0] != state._u32[0]);
    if (!known && acv_be32(vm_base + line_ea) == state._u32[0] &&
        !acv_ring_wait_put(ctx, pend, line_ea, state._u32[0])) {
        return 0;
    }

    if (known) {
        ctx->event_mask = 1024;
        if (ctx->resv_valid) __atomic_store_n(&ctx->resv_valid, 0, __ATOMIC_RELEASE);
        ctx->atomic_stat = 0;
    } else {
        if (pend) acv_state_put_flush(ctx, pend);
        if (!spu_llar_noop_commit(ctx, ACV_LINE_LS, old_line._u32[3]))
            return 0;
        ctx->event_mask = 1024;
    }

    const u128 line = acv_ls_get128(ctx->ls, ACV_LINE_LS);
    const uint32_t get = state._u32[0];
    const uint32_t blk = get & ~127u;
    const uint32_t lsa_raw = r[87]._u32[0];
    const uint32_t lsa = lsa_raw & SPU_LS_MASK;

    ctx->mfc_lsa = lsa_raw;
    ctx->mfc_eal = blk;
    ctx->mfc_size = 128;
    ctx->mfc_tag = 0;
    {
        const int skip_mode = acv_ring_get_skip_mode();
        acv_get_memo* m = acv_get_tls();
        int skip = 0;
        /* Allow skipping even when an inline-payload cmd advanced get past last_get+16,
         * as long as get stays forward inside the same cached 128B block <= m->put. */
        if (m && skip_mode && m->ctx == ctx && m->ea == blk && m->lsa == lsa &&
            m->last_get >= blk && get > m->last_get && get + 16u <= m->put) {
            skip = memcmp(ctx->ls + lsa + (get & 112u), &m->q[(get & 112u) >> 4], 16) == 0;
        }
        ctx->mfc_tag_mask = 1;
        if (skip && lazy && !(ctx->event_mask & 1u)) {
            /* skipped GET inside lazy loop: tag status unchanged */
        } else if (acv_xfer_wait_on()) {
            spu_wrch_xfer_wait(ctx, skip ? 0u : 64u, 2u);
        } else {
            if (!skip) spu_wrch_word(ctx, MFC_Cmd, 64u);
            spu_wrch_word(ctx, MFC_WrTagUpdate, 2u);
        }
        if (m) {
            if (!skip) {
                if (skip_mode && !(lsa & 15u) && lsa + 128u <= SPU_LS_SIZE) {
                    m->ctx = ctx; m->ea = blk; m->lsa = lsa; m->put = line._u32[0];
                    memcpy(m->q, ctx->ls + lsa, 128);
                } else {
                    m->ctx = NULL;
                }
            }
            m->last_get = get;
            if (__builtin_expect(skip_mode == 2, 0)) {
                m->skipped += (unsigned)skip;
                if ((++m->n & ((1ull << 22) - 1)) == 0) acv_get_stats(ctx);
            }
        }
    }

    const u128 r77 = acv_ls_get128(ctx->ls, ACV_STATE_LS);
    const u128 r79 = acv_ls_get128(ctx->ls, (get & 127u) + lsa_raw);
    u128 r75 = r77;
    r75._u32[0] = r77._u32[0] + 16u;
    acv_ls_put128(ctx->ls, ACV_CMD_LS, r79);
    acv_ls_put128(ctx->ls, ACV_STATE_LS, r75);

    if (pend) {
        pend->dirty = 1;
        pend->eal = r75._u32[3];
        f->tag9_status = 512u;
    } else {
        acv_state_put_now(ctx, r75._u32[3], 1);
        f->tag9_status = ctx->mfc_tag_status;
    }
    f->old_line = old_line;
    f->state = state;
    f->line = line;
    f->r77 = r77;
    f->r79 = r79;
    f->r75 = r75;
    return 1;
}

/* ---- Native ring command plan & executor (cmds 7..19, 21 = 90.5% of ring) ---- */
typedef struct acv_loop_plan {
    uint32_t cmd;
    uint32_t state_base;
    uint32_t dirty_base;
    int      has_get;
    uint32_t get_lsa;
    uint32_t get_eal;
    uint32_t get_size;
    uint32_t state_adv;   /* non-zero: add to state.get and mark state PUT dirty */
    u128     cmd_qw;
} acv_loop_plan;

static inline int acv_range_safe(uint32_t lsa, uint32_t sz, uint32_t sp)
{
    if (sz == 0u || lsa > SPU_LS_SIZE || sz > SPU_LS_SIZE - lsa) return 0;
    /* Must not touch ring control/state/segment/buf/done region 0x16860..0x16B90. */
    if (lsa < 0x16B90u && lsa + sz > ACV_SEG_LS) return 0;
    /* Must not touch stack frame [sp-0x1F0, sp+0x20). */
    if (lsa < sp + 0x20u && lsa + sz > sp - 0x1F0u) return 0;
    return 1;
}

static inline int acv_loop_plan_cmd(const uint8_t* ls, uint32_t sp, acv_loop_plan* p)
{
    const u128 c = acv_ls_get128(ls, ACV_CMD_LS);
    const uint32_t w0 = c._u32[0], w1 = c._u32[1], w2 = c._u32[2];
    const uint32_t cmd = w0 & 255u;
    const uint32_t state_base = acv_be32(ls + ACV_STPTR_LS);
    const uint32_t dirty_base = acv_be32(ls + ACV_DTPTR_LS);
    if ((state_base & 15u) || (dirty_base & 15u)) return 0;
    if (dirty_base > SPU_LS_SIZE - 0x200u) return 0;

    p->cmd = cmd;
    p->state_base = state_base;
    p->dirty_base = dirty_base;
    p->has_get = 0;
    p->get_lsa = 0;
    p->get_eal = 0;
    p->get_size = 0;
    p->state_adv = 0;
    p->cmd_qw = c;

    const uint32_t cur_get = acv_be32(ls + ACV_STATE_LS);
    switch (cmd) {
    case 7: {
        const uint32_t dst = state_base + 10320u + (w1 << 2);
        if (!acv_range_safe(dst & ~15u, 16u, sp) || !acv_range_safe(dirty_base, 16u, sp)) return 0;
        return 1;
    }
    case 8: {
        const uint32_t idx = w1 * 24u + w2;
        const uint32_t dst = state_base + 10672u + (idx << 2);
        const uint32_t dflg = (dirty_base + 16u + w1) & (SPU_LS_MASK & ~15u);
        if (!acv_range_safe(dst & ~15u, 16u, sp) || !acv_range_safe(dflg, 16u, sp)) return 0;
        return 1;
    }
    case 9:
        p->has_get = 1;
        p->get_lsa = state_base + 80u;
        p->get_eal = cur_get;
        p->get_size = 16u;
        p->state_adv = 16u;
        if (!acv_range_safe(dirty_base, 16u, sp)) return 0;
        break;
    case 10: {
        const uint32_t sz = w0 >> 8;
        const uint32_t dflg = (dirty_base + 16u + w1) & (SPU_LS_MASK & ~15u);
        p->has_get = 1;
        p->get_lsa = state_base + 240u + (w1 << 5);
        p->get_eal = cur_get;
        p->get_size = sz;
        p->state_adv = sz;
        if (!acv_range_safe(dflg, 16u, sp)) return 0;
        break;
    }
    case 11:
        p->has_get = 1;
        p->get_lsa = state_base + 10192u;
        p->get_eal = w1;
        p->get_size = 128u;
        break;
    case 12:
        p->has_get = 1;
        p->get_lsa = state_base + 880u + (w1 << 4);
        p->get_eal = cur_get;
        p->get_size = 16u;
        p->state_adv = 16u;
        break;
    case 13:
        p->has_get = 1;
        p->get_lsa = state_base + 1136u;
        p->get_eal = w1;
        p->get_size = 16u;
        break;
    case 14:
        p->has_get = 1;
        p->get_lsa = state_base + (w1 << 4);
        p->get_eal = cur_get;
        p->get_size = 16u;
        p->state_adv = 16u;
        if (!acv_range_safe(dirty_base, 16u, sp)) return 0;
        break;
    case 15:
        p->has_get = 1;
        p->get_lsa = state_base + 64u;
        p->get_eal = w1;
        p->get_size = 16u;
        if (!acv_range_safe(dirty_base, 16u, sp)) return 0;
        break;
    case 16:
        if (!acv_range_safe(state_base + 0x60u, 16u, sp) || !acv_range_safe(dirty_base, 16u, sp)) return 0;
        return 1;
    case 17:
        p->has_get = 1;
        p->get_lsa = state_base + 1152u;
        p->get_eal = w1;
        p->get_size = 32u;
        break;
    case 18:
        p->has_get = 1;
        p->get_lsa = state_base + 1184u;
        p->get_eal = w1;
        p->get_size = 48u;
        break;
    case 19: {
        const uint32_t sz = w0 >> 8;
        p->has_get = 1;
        p->get_lsa = state_base + 1232u + (w1 << 4);
        p->get_eal = cur_get;
        p->get_size = sz;
        p->state_adv = sz;
        if (!acv_range_safe(dirty_base + 0x40u, 16u, sp)) return 0;
        break;
    }
    case 21: {
        const uint32_t sz = w0 >> 8;
        p->has_get = 1;
        p->get_lsa = state_base + 5328u + (w1 << 4);
        p->get_eal = cur_get;
        p->get_size = sz;
        p->state_adv = sz;
        break;
    }
    default:
        return 0;
    }

    if (p->has_get) {
        if (p->get_size < 16u || p->get_size > 16384u) return 0;
        if ((p->get_lsa | p->get_eal | p->get_size) & 15u) return 0;
        if (p->get_eal < 0x10000u || p->get_eal > 0xE0000000u - p->get_size) return 0;
        if (!acv_range_safe(p->get_lsa, p->get_size, sp)) return 0;
    }
    return 1;
}

static inline void acv_loop_apply_ls(uint8_t* ls, const acv_loop_plan* p)
{
    const u128 c = p->cmd_qw;
    const uint32_t w1 = c._u32[1], w2 = c._u32[2], w3 = c._u32[3];
    switch (p->cmd) {
    case 7: {
        const uint32_t dst = (p->state_base + 10320u + (w1 << 2)) & SPU_LS_MASK;
        acv_put_be32(ls + (dst & ~3u), w2);
        const u128 r50 = spu_rotqbyi(c, 4);
        const u128 r39 = spu_andi(r50, 15);
        const u128 r38 = acv_ls_get128(ls, ACV_LUT7_LS + (w1 & 240u));
        const u128 r37 = acv_ls_get128(ls, p->dirty_base);
        const u128 r35 = spu_or(spu_shufb(r38, r38, r39), r37);
        acv_ls_put128(ls, p->dirty_base, r35);
        break;
    }
    case 8: {
        const uint32_t idx = w1 * 24u + w2;
        const uint32_t dst = (p->state_base + 10672u + (idx << 2)) & SPU_LS_MASK;
        acv_put_be32(ls + (dst & ~3u), w3);
        acv_ls_put128(ls, p->dirty_base + 16u + w1, spu_il(1));
        break;
    }
    case 9:
    case 15: {
        const u128 d0 = acv_ls_get128(ls, p->dirty_base);
        acv_ls_put128(ls, p->dirty_base, spu_ori(d0, 16));
        break;
    }
    case 14: {
        /* ACVD loc_00005BDC/00006100: if *(uint8_t*)(state_base + (w1<<4)) == 11,
         * OR dirty_base[0] with 17 (sets bit 0 in addition to bit 4); else 16. */
        const u128 d0 = acv_ls_get128(ls, p->dirty_base);
        const int is11 = (ls[p->get_lsa & SPU_LS_MASK] == 11u);
        acv_ls_put128(ls, p->dirty_base, spu_ori(d0, is11 ? 17 : 16));
        break;
    }
    case 10:
        acv_ls_put128(ls, p->dirty_base + 16u + w1, spu_il(1));
        break;
    case 12: {
        u128 add;
        add._u32[0] = w3 << 8;
        add._u32[1] = w2;
        add._u32[2] = 0u - w2;
        add._u32[3] = w2;
        const u128 cur = acv_ls_get128(ls, p->get_lsa);
        acv_ls_put128(ls, p->get_lsa, spu_a(add, cur));
        break;
    }
    case 16: {
        u128 v;
        v._u32[0] = (w1 >> 16) & 0xFFFFu;
        v._u32[1] = w1 & 0xFFFFu;
        v._u32[2] = (w2 >> 16) & 0xFFFFu;
        v._u32[3] = w2 & 0xFFFFu;
        acv_ls_put128(ls, p->state_base + 0x60u, v);
        const u128 d0 = acv_ls_get128(ls, p->dirty_base);
        acv_ls_put128(ls, p->dirty_base, spu_ori(d0, 16));
        break;
    }
    case 19: {
        const u128 r80 = spu_rotmi(c, -8);
        const u128 r81 = spu_rotqbyi(c, 4);
        const u128 r26 = spu_a(spu_rotmi(r80, -4), r81);
        const u128 r24 = acv_ls_get128(ls, p->dirty_base + 0x40u);
        const u128 r25 = spu_cgt(r26, r24);
        acv_ls_put128(ls, p->dirty_base + 0x40u, spu_selb(r24, r26, r25));
        break;
    }
    default:
        break;
    }
    if (p->state_adv) {
        u128 st = acv_ls_get128(ls, ACV_STATE_LS);
        st._u32[0] += p->state_adv;
        acv_ls_put128(ls, ACV_STATE_LS, st);
    }
}

/* ---- ACV_NATIVE_LOOP=2 self-check against lifted execution ---- */
typedef struct acv_loop_check {
    int pending;
    int bad;
    uint32_t cmd;
    uint32_t sp;
    uint8_t* ls;
    unsigned long long count, n, miss, skip, prints;
} acv_loop_check;
ACV_DEF_TLS(acv_loop_check, t_acv_loop, acv_loop_tls)

ACV_NOINLINE void acv_loop_check_start(spu_context* ctx, const acv_loop_plan* p, uint32_t sp)
{
    acv_loop_check* k = acv_loop_tls();
    if (!k) return;
    if (!k->ls && !(k->ls = (uint8_t*)ACV_HOOK_MALLOC(SPU_LS_SIZE))) return;
    memcpy(k->ls, ctx->ls, SPU_LS_SIZE);
    if (p->has_get) {
        memcpy(k->ls + (p->get_lsa & SPU_LS_MASK), vm_base + p->get_eal, p->get_size);
    }
    acv_loop_apply_ls(k->ls, p);
    k->cmd = p->cmd;
    k->sp = sp;
    k->pending = 1;
}

ACV_NOINLINE void acv_loop_check_end(spu_context* ctx)
{
    acv_loop_check* k = acv_loop_tls_peek();
    if (!k) return;
    k->pending = 0;
    if ((uint32_t)(ctx->pc & SPU_LS_MASK) != ACV_POST_END) { k->skip++; return; }
    const uint32_t lo = k->sp - 0x1F0u, hi = k->sp + 0x20u;
    uint32_t bad = ~0u;
    for (uint32_t a = 0; a < SPU_LS_SIZE; a += 16u) {
        if ((a + 16u > lo && a < hi) || a == ACV_CUR_LS) continue;
        if (memcmp(k->ls + a, ctx->ls + a, 16u) != 0) { bad = a; break; }
    }
    k->n++;
    if (bad != ~0u) {
        k->miss++;
        k->bad = 1;
        if (k->prints++ < 8) {
            fprintf(stderr, "[acv-loop] spu=%u cmd %u MISMATCH at LS 0x%05X: "
                    "lifted %08X %08X %08X %08X, loop %08X %08X %08X %08X -- loop off\n",
                    ctx->spu_id, k->cmd, bad,
                    acv_be32(ctx->ls + bad), acv_be32(ctx->ls + bad + 4),
                    acv_be32(ctx->ls + bad + 8), acv_be32(ctx->ls + bad + 12),
                    acv_be32(k->ls + bad), acv_be32(k->ls + bad + 4),
                    acv_be32(k->ls + bad + 8), acv_be32(k->ls + bad + 12));
            fflush(stderr);
        }
    } else if ((k->n & (k->n - 1)) == 0 && k->n >= 64) {
        fprintf(stderr, "[acv-loop] spu=%u check: %llu compared, %llu mismatches, %llu skipped\n",
                ctx->spu_id, k->n, k->miss, k->skip);
        fflush(stderr);
    }
}

/* Tight native execution loop over consecutive simple ring commands.
 * Returns 1 to dispatch the pending non-simple command at 0x5524, or 0 to
 * fall back to lifted 0x5420 (empty ring or yield). */
ACV_NOINLINE int acv_ring_loop(spu_context* ctx, acv_fetched* f0, acv_state_pend* pend, int mode)
{
    const unsigned gen = ps3_env_gen;
    const uint32_t sp = ctx->gpr[1]._u32[0];
    acv_loop_check* loop_peek = acv_loop_tls_peek();
    if ((loop_peek && loop_peek->bad) || acv_loop_yield(ctx, gen) || acv_native_post_mode() != 1) {
        acv_state_put_flush(ctx, pend);
        acv_ring_fetch_regs(ctx, f0);
        return 1;
    }
    if ((sp & 15u) || sp < 0x200u || sp > SPU_LS_SIZE - 0x20u ||
        (sp - 0x1F0u < ACV_DESC_LS + 16u && sp + 0x20u > ACV_SEG_LS)) {
        acv_state_put_flush(ctx, pend);
        acv_ring_fetch_regs(ctx, f0);
        return 1;
    }
    const u128 desc = acv_ls_get128(ctx->ls, ACV_DESC_LS);
    if (!(desc._u32[1] > desc._u32[2])) {
        acv_state_put_flush(ctx, pend);
        acv_ring_fetch_regs(ctx, f0);
        return 1;
    }
    if (acv_be32(ctx->ls + ACV_DONE_LS) != 0u) {
        acv_state_put_flush(ctx, pend);
        acv_ring_fetch_regs(ctx, f0);
        return 1;
    }

    acv_loop_plan p;
    if (!acv_loop_plan_cmd(ctx->ls, sp, &p)) {
        acv_state_put_flush(ctx, pend);
        acv_ring_fetch_regs(ctx, f0);
        return 1;
    }

    if (__builtin_expect(mode == 2, 0)) {
        acv_state_put_flush(ctx, pend);
        acv_ring_fetch_regs(ctx, f0);
        acv_loop_check* lk = acv_loop_tls();
        if (lk && ++lk->count % acv_native_loop_every() == 0u)
            acv_loop_check_start(ctx, &p, sp);
        return 1;
    }

    const int every = acv_ring_put_every();
    const int one = acv_xfer_wait_on();
    const int hist_on = (g_acv_ring_hist_gen != ps3_env_gen || g_acv_ring_hist);
    const int32_t img = ctx->module_img_a00 ? ctx->module_img_a00 : (int32_t)ctx->image_id;
    acv_fetched f = *f0;
    u128 last_cmd = p.cmd_qw;
    unsigned n = 0;
    int out = 1;

    for (;;) {
        if (p.has_get) {
            ctx->mfc_lsa = p.get_lsa;
            ctx->mfc_eah = 0;
            ctx->mfc_eal = p.get_eal;
            ctx->mfc_size = p.get_size;
            ctx->mfc_tag = 0;
            ctx->mfc_tag_mask = 1;
            if (one) {
                spu_wrch_xfer_wait(ctx, 64u, 1u);
            } else {
                spu_wrch_word(ctx, MFC_Cmd, 64u);
                spu_wrch_word(ctx, MFC_WrTagUpdate, 1u);
            }
        }
        acv_loop_apply_ls(ctx->ls, &p);
        if (p.state_adv) {
            pend->dirty = 1;
            pend->eal = acv_be32(ctx->ls + ACV_STATE_LS + 12u);
        }
        if (every <= 1 || ++pend->count >= every) {
            acv_state_put_flush(ctx, pend);
        }
        last_cmd = p.cmd_qw;
        n++;

        if (acv_loop_yield(ctx, gen) || !acv_ring_fetch_take(ctx, &f, 1, pend)) {
            if (hist_on) acv_ring_hist_count(ctx, 0);
            out = 0;
            break;
        }
        if (hist_on) acv_ring_hist_count(ctx, 1);
        if (acv_loop_yield(ctx, gen) || !acv_loop_plan_cmd(ctx->ls, sp, &p)) {
            out = 1;
            break;
        }
    }

    acv_state_put_flush(ctx, pend);
    acv_ring_post_apply(ctx, sp, desc, spu_andi(last_cmd, 255), img);
    ctx->steps += n * 3u;
    if (out) {
        acv_ring_fetch_regs(ctx, &f);
    }
    return out;
}

int acv_hook_ring_fetch(spu_context* ctx)
{
    if (__builtin_expect(g_acv_post_checking, 0)) acv_ring_post_check(ctx);
    acv_loop_check* loop_peek = acv_loop_tls_peek();
    if (__builtin_expect(loop_peek && loop_peek->pending, 0)) acv_loop_check_end(ctx);

    const int lmode = acv_native_loop_mode();
    acv_fetched f;
    acv_state_pend pend = { 0, 0, 0 };
    const int took = acv_ring_fetch_take(ctx, &f, 0, lmode ? &pend : NULL);
    if (__builtin_expect(g_acv_ring_hist_gen != ps3_env_gen || g_acv_ring_hist, 0))
        acv_ring_hist_count(ctx, took);
    if (!took) return 0;
    if (lmode) return acv_ring_loop(ctx, &f, &pend, lmode);
    acv_ring_fetch_regs(ctx, &f);
    return 1;
}

/* ============================================================================
 * FMOD Ex PS3 SPU mixer hooks (spu_0003_at_01BA7A00.elf, image 4)
 *
 * Wired via spu_lifter.py --regions:
 *   --native-block 0x110A4-0x110BC=acv_hook_fmod_throttle
 *   --native-block 0x4948-0x49D0=acv_hook_fmod_mix8
 *
 * Live knobs:
 *   ACV_NATIVE_FMOD_THROTTLE=0|1 (default 1) skip 17,500x SPU_RdDec bus-yield spin
 *   ACV_NATIVE_FMOD_MIX8=0|1     (default 1) SIMD 8-ch output float mix matrix
 * ============================================================================ */

static inline int acv_fmod_throttle_enabled(void)
{
    static int s_en = -1;
    PS3_KNOB(s_en, getenv("ACV_NATIVE_FMOD_THROTTLE") ? atoi(getenv("ACV_NATIVE_FMOD_THROTTLE")) : 1);
    return s_en != 0;
}

static inline int acv_fmod_mix8_enabled(void)
{
    static int s_en = -1;
    PS3_KNOB(s_en, getenv("ACV_NATIVE_FMOD_MIX8") ? atoi(getenv("ACV_NATIVE_FMOD_MIX8")) : 1);
    return s_en != 0;
}

/* 0x110A4..0x110BC: PS3 EIB memory-bus throttle busy-wait loop.
 * On PS3, FMOD accumulates elapsed mix ms in LS[0x15CC0] via SPU_RdDec and,
 * when > 1.0 ms, spins 17,500 iterations of `rdch $r2, SPU_RdDec` (~30 us on
 * Cell SPU) before zeroing LS[0x15CC0]. On host CPUs each SPU_RdDec calls
 * clock_gettime(), turning the loop into a ~1.5-2 ms self-inflicted stall
 * that triggers recursively during heavy combat and drops 5.33 ms audio blocks. */
int acv_hook_fmod_throttle(spu_context* ctx)
{
    if (!acv_fmod_throttle_enabled() ||
        g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx)
        return 0;
    const uint32_t cur = ctx->gpr[3]._u32[0];
    const uint32_t lim = ctx->gpr[4]._u32[0];
    if (cur >= lim || lim != 17500u)
        return 0;

    ctx->gpr[3]  = ctx->gpr[4];
    ctx->gpr[2]  = spu_rdch(ctx, SPU_RdDec);
    ctx->gpr[49] = spu_ceq(ctx->gpr[3], ctx->gpr[4]);
    ctx->gpr[50] = spu_zero();
    spu_ls_write128(ctx, 0x15CC0u, ctx->gpr[50]);
    return 1;
}

/* 0x4948..0x49D0: FMOD 8-channel output float mix-matrix accumulate:
 *   for s in 0..r86-1:
 *     for j in 0..7:
 *       out[s*8 + j] += sum_{k=0..7} in[s*in_stride + k] * mat[j*16 + k]
 * Jumps directly to 0x49D0 (`brnz $r63, 0x45E0`, function epilogue). */
int acv_hook_fmod_mix8(spu_context* ctx)
{
    if (!acv_fmod_mix8_enabled() ||
        g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx)
        return 0;

    if (ctx->gpr[14]._u32[0] != 0u)
        return 0;

    const uint32_t out_base    = ctx->gpr[84]._u32[0];
    const uint32_t num_samples = ctx->gpr[86]._u32[0];
    if (num_samples == 0u || num_samples > 4096u)
        return 0;

    const uint32_t in_base   = ctx->gpr[83]._u32[0];
    const uint32_t in_stride = ctx->gpr[7]._u32[0];
    const uint32_t mat_base  = ctx->gpr[80]._u32[0];

    /* Require 4-byte alignment and strictly in-bounds LS ranges (no wrap). */
    if (((out_base | in_base | in_stride | mat_base) & 3u) != 0u)
        return 0;
    const uint64_t out_end = (uint64_t)out_base + (uint64_t)num_samples * 32ull;
    const uint64_t in_end  = (uint64_t)in_base + (uint64_t)(num_samples - 1u) * (uint64_t)in_stride + 32ull;
    const uint64_t mat_end = (uint64_t)mat_base + 512ull;
    if (out_end > 0x40000ull || in_end > 0x40000ull || mat_end > 0x40000ull)
        return 0;

    /* Reject overlapping output buffer so transposed SIMD matches sequential order. */
    if ((out_end > (uint64_t)in_base && in_end > (uint64_t)out_base) ||
        (out_end > (uint64_t)mat_base && mat_end > (uint64_t)out_base))
        return 0;

    uint8_t* const ls = ctx->ls;

    /* Safe exponent ceiling (exp < 177 -> |v| < 2^50 ~= 1.12e15): guarantees
     * |out + sum(in[k]*mat[j][k])| < 2^104 << FLT_MAX, so neither IEEE NaN/Inf,
     * nor SPU extended-exponent (0xFF) values, nor arithmetic overflow can occur.
     * Any exceptional value falls back atomically to lifted SPU code BEFORE
     * mutating a single byte of LS. */
    const uint32_t max_safe_exp = 0x58800000u;

    /* Load and transpose 8x8 mix matrix: mt[k][j] = mat[j][k] (64-byte row stride). */
    float mt[8][8];
    for (int j = 0; j < 8; j++) {
        const uint8_t* row = ls + mat_base + (uint32_t)j * 64u;
        for (int k = 0; k < 8; k++) {
            uint32_t bits;
            memcpy(&bits, row + (uint32_t)k * 4u, 4);
            bits = SPU_BSWAP32(bits);
            const uint32_t exp = bits & 0x7F800000u;
            if (exp >= max_safe_exp)
                return 0;
            /* Flush subnormals and -0.0f to +0.0f to match SPU DAZ. */
            if (exp == 0u)
                bits = 0u;
            float v;
            memcpy(&v, &bits, 4);
            mt[k][j] = v;
        }
    }

#if defined(__SSE4_1__)
    const __m128i bswap_mask = _mm_setr_epi8(
        3, 2, 1, 0,  7, 6, 5, 4,  11, 10, 9, 8,  15, 14, 13, 12);
    const __m128i exp_mask = _mm_set1_epi32(0x7F800000);
    const __m128i exp_lim  = _mm_set1_epi32(0x58000000); /* > 0x58000000 <=> >= 0x58800000 */
    const __m128i zero_i   = _mm_setzero_si128();

    /* Atomic pre-scan of all input and existing output samples before writing LS. */
    {
        __m128i bad = zero_i;
        uint32_t ip = in_base;
        uint32_t op = out_base;
        for (uint32_t s = 0; s < num_samples; s++) {
            __m128i i0 = _mm_and_si128(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + ip)), bswap_mask), exp_mask);
            __m128i i1 = _mm_and_si128(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + ip + 16u)), bswap_mask), exp_mask);
            __m128i o0 = _mm_and_si128(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + op)), bswap_mask), exp_mask);
            __m128i o1 = _mm_and_si128(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + op + 16u)), bswap_mask), exp_mask);
            bad = _mm_or_si128(bad, _mm_cmpgt_epi32(i0, exp_lim));
            bad = _mm_or_si128(bad, _mm_cmpgt_epi32(i1, exp_lim));
            bad = _mm_or_si128(bad, _mm_cmpgt_epi32(o0, exp_lim));
            bad = _mm_or_si128(bad, _mm_cmpgt_epi32(o1, exp_lim));
            ip += in_stride;
            op += 32u;
        }
        if (_mm_movemask_epi8(bad) != 0)
            return 0;
    }

    __m128 mlo[8], mhi[8];
    for (int k = 0; k < 8; k++) {
        mlo[k] = _mm_loadu_ps(&mt[k][0]);
        mhi[k] = _mm_loadu_ps(&mt[k][4]);
    }

    uint32_t ip = in_base;
    uint32_t op = out_base;
    for (uint32_t s = 0; s < num_samples; s++) {
        __m128i in0i = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + ip)), bswap_mask);
        __m128i in1i = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + ip + 16u)), bswap_mask);
        in0i = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(in0i, exp_mask), zero_i), in0i);
        in1i = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(in1i, exp_mask), zero_i), in1i);
        __m128 in0 = _mm_castsi128_ps(in0i);
        __m128 in1 = _mm_castsi128_ps(in1i);

        __m128 k0 = _mm_shuffle_ps(in0, in0, _MM_SHUFFLE(0, 0, 0, 0));
        __m128 k1 = _mm_shuffle_ps(in0, in0, _MM_SHUFFLE(1, 1, 1, 1));
        __m128 k2 = _mm_shuffle_ps(in0, in0, _MM_SHUFFLE(2, 2, 2, 2));
        __m128 k3 = _mm_shuffle_ps(in0, in0, _MM_SHUFFLE(3, 3, 3, 3));
        __m128 k4 = _mm_shuffle_ps(in1, in1, _MM_SHUFFLE(0, 0, 0, 0));
        __m128 k5 = _mm_shuffle_ps(in1, in1, _MM_SHUFFLE(1, 1, 1, 1));
        __m128 k6 = _mm_shuffle_ps(in1, in1, _MM_SHUFFLE(2, 2, 2, 2));
        __m128 k7 = _mm_shuffle_ps(in1, in1, _MM_SHUFFLE(3, 3, 3, 3));

        __m128 acc0 = _mm_mul_ps(k0, mlo[0]);
        __m128 acc1 = _mm_mul_ps(k0, mhi[0]);
#if defined(__FMA__)
        acc0 = _mm_fmadd_ps(k1, mlo[1], acc0); acc1 = _mm_fmadd_ps(k1, mhi[1], acc1);
        acc0 = _mm_fmadd_ps(k2, mlo[2], acc0); acc1 = _mm_fmadd_ps(k2, mhi[2], acc1);
        acc0 = _mm_fmadd_ps(k3, mlo[3], acc0); acc1 = _mm_fmadd_ps(k3, mhi[3], acc1);
        acc0 = _mm_fmadd_ps(k4, mlo[4], acc0); acc1 = _mm_fmadd_ps(k4, mhi[4], acc1);
        acc0 = _mm_fmadd_ps(k5, mlo[5], acc0); acc1 = _mm_fmadd_ps(k5, mhi[5], acc1);
        acc0 = _mm_fmadd_ps(k6, mlo[6], acc0); acc1 = _mm_fmadd_ps(k6, mhi[6], acc1);
        acc0 = _mm_fmadd_ps(k7, mlo[7], acc0); acc1 = _mm_fmadd_ps(k7, mhi[7], acc1);
#else
        acc0 = _mm_add_ps(_mm_mul_ps(k1, mlo[1]), acc0); acc1 = _mm_add_ps(_mm_mul_ps(k1, mhi[1]), acc1);
        acc0 = _mm_add_ps(_mm_mul_ps(k2, mlo[2]), acc0); acc1 = _mm_add_ps(_mm_mul_ps(k2, mhi[2]), acc1);
        acc0 = _mm_add_ps(_mm_mul_ps(k3, mlo[3]), acc0); acc1 = _mm_add_ps(_mm_mul_ps(k3, mhi[3]), acc1);
        acc0 = _mm_add_ps(_mm_mul_ps(k4, mlo[4]), acc0); acc1 = _mm_add_ps(_mm_mul_ps(k4, mhi[4]), acc1);
        acc0 = _mm_add_ps(_mm_mul_ps(k5, mlo[5]), acc0); acc1 = _mm_add_ps(_mm_mul_ps(k5, mhi[5]), acc1);
        acc0 = _mm_add_ps(_mm_mul_ps(k6, mlo[6]), acc0); acc1 = _mm_add_ps(_mm_mul_ps(k6, mhi[6]), acc1);
        acc0 = _mm_add_ps(_mm_mul_ps(k7, mlo[7]), acc0); acc1 = _mm_add_ps(_mm_mul_ps(k7, mhi[7]), acc1);
#endif
        __m128i out0i = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + op)), bswap_mask);
        __m128i out1i = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + op + 16u)), bswap_mask);
        out0i = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(out0i, exp_mask), zero_i), out0i);
        out1i = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(out1i, exp_mask), zero_i), out1i);
        __m128i res0i = _mm_castps_si128(_mm_add_ps(_mm_castsi128_ps(out0i), acc0));
        __m128i res1i = _mm_castps_si128(_mm_add_ps(_mm_castsi128_ps(out1i), acc1));
        res0i = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(res0i, exp_mask), zero_i), res0i);
        res1i = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(res1i, exp_mask), zero_i), res1i);
        _mm_storeu_si128((__m128i*)(ls + op), _mm_shuffle_epi8(res0i, bswap_mask));
        _mm_storeu_si128((__m128i*)(ls + op + 16u), _mm_shuffle_epi8(res1i, bswap_mask));

        ip += in_stride;
        op += 32u;
    }
#else
    /* Atomic pre-scan of all input and existing output samples before writing LS. */
    {
        uint32_t ip = in_base;
        uint32_t op = out_base;
        for (uint32_t s = 0; s < num_samples; s++) {
            for (int i = 0; i < 8; i++) {
                uint32_t ib, ob;
                memcpy(&ib, ls + ip + (uint32_t)i * 4u, 4);
                memcpy(&ob, ls + op + (uint32_t)i * 4u, 4);
                if ((SPU_BSWAP32(ib) & 0x7F800000u) >= max_safe_exp ||
                    (SPU_BSWAP32(ob) & 0x7F800000u) >= max_safe_exp)
                    return 0;
            }
            ip += in_stride;
            op += 32u;
        }
    }
    uint32_t ip = in_base;
    uint32_t op = out_base;
    for (uint32_t s = 0; s < num_samples; s++) {
        float inv[8];
        for (int k = 0; k < 8; k++) {
            uint32_t bits;
            memcpy(&bits, ls + ip + (uint32_t)k * 4u, 4);
            bits = SPU_BSWAP32(bits);
            if ((bits & 0x7F800000u) == 0u) bits = 0u;
            memcpy(&inv[k], &bits, 4);
        }
        for (int j = 0; j < 8; j++) {
            float acc = 0.0f;
            for (int k = 0; k < 8; k++)
                acc += inv[k] * mt[k][j];
            uint32_t obits;
            memcpy(&obits, ls + op + (uint32_t)j * 4u, 4);
            obits = SPU_BSWAP32(obits);
            if ((obits & 0x7F800000u) == 0u) obits = 0u;
            float prev;
            memcpy(&prev, &obits, 4);
            float res = prev + acc;
            uint32_t rbits;
            memcpy(&rbits, &res, 4);
            if ((rbits & 0x7F800000u) == 0u) rbits = 0u;
            rbits = SPU_BSWAP32(rbits);
            memcpy(ls + op + (uint32_t)j * 4u, &rbits, 4);
        }
        ip += in_stride;
        op += 32u;
    }
#endif

    /* Update loop-carried registers to match exit at 0x49D0 (`brnz $r63, 0x45E0`). */
    ctx->gpr[10] = spu_splat_u32(op);
    ctx->gpr[84] = spu_splat_u32(op);
    ctx->gpr[12] = spu_il(8);
    ctx->gpr[13] = spu_il(512);
    ctx->gpr[14] = spu_splat_u32(num_samples);
    ctx->gpr[83] = spu_splat_u32(ip - in_stride);
    ctx->gpr[63] = spu_ceq(ctx->gpr[86], ctx->gpr[14]);
    return 1;
}

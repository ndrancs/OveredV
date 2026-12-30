/*
 * Armored Core V (BLUS30516 01.03) - native SPU hooks for Dantelion2 HighGraphics
 * ring consumer (spu_0001_at_01A20380.elf, FNV 0x12ABAE224507909A).
 *
 * Wired via spu_lifter.py:
 *   --bi-switch 0x5548=0x554C:43 --bi-switch 0x9230=0x9234:16
 *   --bi-switch 0x11958=0x1195C:4 --bi-switch 0x12500=0x12504:4
 *   --native-hook 0x6178=acv_hook_spu1_flush_rs0
 *   --native-hook 0x6680=acv_hook_spu1_flush_rs
 *   --native-hook 0x6E58=acv_hook_spu1_flush_fp
 *   --native-hook 0x7638=acv_hook_spu1_flush_rs3
 *   --native-hook 0x7928=acv_hook_spu1_flush_rs2
 *   --native-hook 0x8128=acv_hook_spu1_flush_tex
 *   --native-hook 0x8DA8=acv_hook_spu1_flush_vp_rt
 *   --native-hook 0x9D50=acv_hook_spu1_flush_vp
 *   --native-hook 0xA580=spu_hook_put_wait
 *   --native-hook 0xA6F0=acv_hook_get_wait
 *   --native-hook 0x12F90=acv_hook_jq_push
 *   --native-hook 0x131E0=acv_hook_jq_trysync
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
 *   ACV_NATIVE_LOOP_FAST_GET=0|1 (default 1) inline direct main-RAM memcpy GETs in ring loop
 *   ACV_SPU_FLUSH_VP=0|1|2     (default 1) 0x9D50 fast VP constant-group diff & flush; 2 checks vs lifted
 *   ACV_SPU_FLUSH_RS=0|1|2     (default 1) 0x6680 fast render-state (alpha/stencil) diff & flush; 2 checks vs lifted
 *   ACV_SPU_FLUSH_FP=0|1|2     (default 1) 0x6E58 fast FP program & constant diff/patch flush; 2 checks vs lifted
 *   ACV_SPU_FLUSH_TEX=0|1|2    (default 1) 0x8128 fast texture/sampler (16 frag + 4 vert) diff & flush; 2 checks vs lifted
 *   ACV_RING_PUT_EVERY=<n>     (default 16) defer tag-9 state PUT every n cmds inside acv_ring_loop
 *   ACV_RING_GET_SKIP=0|1|2    (default 1) skip redundant 128B command block GETs; 2 prints stats
 *   ACV_RING_WAIT=<n>          (default 16) pause cap on empty-ring poll before lifted GETLLAR wait
 *   ACV_NATIVE_POST=0|1|2      (default 1) 0x56E8-0x56F8 post block (0x37B0 fast path); 2 checks vs lifted
 *   ACV_JQ_BACKOFF=0|1         (default 1) read-only EAGAIN backoff on 0x131E0/0x12F90 JobQueue spin
 *   ACV_RING_HIST=<n>          (default 0) print ring command histogram every n commands
 */

#include <stdint.h>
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
void spu_0001_at_01A20380_spu_func_00006178(spu_context* ctx);
void spu_0001_at_01A20380_spu_func_00006680(spu_context* ctx);
void spu_0001_at_01A20380_spu_func_00006E58(spu_context* ctx);
void spu_0001_at_01A20380_spu_func_00007638(spu_context* ctx);
void spu_0001_at_01A20380_spu_func_00007928(spu_context* ctx);
void spu_0001_at_01A20380_spu_func_00008128(spu_context* ctx);
void spu_0001_at_01A20380_spu_func_00008DA8(spu_context* ctx);
void spu_0001_at_01A20380_spu_func_00009D50(spu_context* ctx);

static int acv_loop_fast_get_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_NATIVE_LOOP_FAST_GET", 1));
    return on;
}

#define ACV_SEG_LS    0x166E0u   /* FIFO segment struct; +0xB0 (0x16790) = next output cur */
#define ACV_CUR_LS    0x16790u
#define ACV_DESC_LS   0x167D0u   /* local RSX buffer descriptor {base, limit, cur, 0} */
#define ACV_STPTR_LS  0x167E0u   /* word 0: state_base in LS */
#define ACV_DTPTR_LS  0x167F0u   /* word 0: dirty_base in LS */
#define ACV_STATE_LS  0x16800u   /* word 0: get; word 3: state home EAL */
#define ACV_LINE_LS   0x16880u   /* control line copy (GETLLAR target): word 0 = put, word 3 = line EAL */
#define ACV_CMD_LS    0x16970u   /* active 16-byte ring command */
#define ACV_BUF_LS    0x16980u   /* 128-byte command block fetch buffer (r85) */
#define ACV_DONE_LS   0x16A00u   /* non-zero exits ring loop */
#define ACV_POST_END  0x056F8u   /* loop test after brsl 0x37B0 */
#define ACV_LUT7_LS   0x16000u   /* cmd 7 dirty-bit lookup table */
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
void acv_jqn_ext_push(const uint8_t* desc, uint32_t size, int port_idle);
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

static inline int acv_jq_port_spurs_idle(const uint8_t* p)
{
    const uint32_t w0 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x00u), __ATOMIC_ACQUIRE));
    const uint32_t w4 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x10u), __ATOMIC_ACQUIRE));
    const uint8_t  b6 = __atomic_load_n(p + 0x16u, __ATOMIC_ACQUIRE);
    if (b6 != 0u || (w0 & 0x80000000u) != 0u || w4 > 0x0FFFFFFFu) return 0;
    const int32_t sem = ((int32_t)(w0 << 3)) >> 3;
    return sem >= (int32_t)w4;
}

static inline int acv_jq_port_structural_ok(const uint8_t* p, uint32_t size, uint8_t* lock_out)
{
    const uint32_t w4 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x10u), __ATOMIC_ACQUIRE));
    const uint32_t w5 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x14u), __ATOMIC_ACQUIRE));
    const uint32_t w6 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x18u), __ATOMIC_ACQUIRE));
    const uint32_t w7 = __builtin_bswap32(__atomic_load_n((const uint32_t*)(p + 0x1Cu), __ATOMIC_ACQUIRE));
    const uint16_t max_sz = (uint16_t)(w7 & 0xFFFFu);
    if (lock_out) *lock_out = (uint8_t)((w5 >> 8) & 0xFFu);
    if (w6 == 0u) return 0;                  /* closed -> 0x80410A09 */
    if (size > (uint32_t)max_sz) return 0;   /* inval  -> 0x80410A02 */
    if (w4 > 0x0FFFFFFEu) return 0;          /* busy   -> 0x80410A0A */
    return 1;
}

#ifndef OVERED_SKU_EDGEGEOM_EA
#define OVERED_SKU_EDGEGEOM_EA   0x01A25580u
#endif
#ifndef OVERED_SKU_EDGEGEOM_SIZE
#define OVERED_SKU_EDGEGEOM_SIZE 0xAC20u
#endif

static inline int acv_is_edgegeom_desc(const uint8_t* d)
{
    const uint32_t hi = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | d[3];
    const uint32_t lo = (((uint32_t)d[4] << 24) | ((uint32_t)d[5] << 16) | ((uint32_t)d[6] << 8) | d[7]) & ~1u;
    const uint32_t sz = (uint32_t)(((uint16_t)d[8] << 8) | d[9]) << 4;
    return hi == 0u && lo == OVERED_SKU_EDGEGEOM_EA && sz == OVERED_SKU_EDGEGEOM_SIZE;
}

int acv_hook_jq_push(spu_context* ctx)
{
    if (!vm_base) return 0;
    const u128* r = ctx->gpr;
    const uint32_t eah = r[3]._u32[0], eal = r[3]._u32[1];
    const uint32_t job_ls = r[4]._u32[0], size = r[5]._u32[0];
    const uint32_t tag = r[6]._u32[0], dma_tag = r[7]._u32[0];
    if (eah != 0u || eal < 0x10000u || (eal & 127u) != 0u) return 0;
    if (job_ls == 0u || (job_ls & 15u) != 0u) return 0;
    if ((size != 64u && (size & 127u) != 0u) || size > 1023u) return 0;
    if (tag > 15u || dma_tag > 31u) return 0;
    const int is_256 = (size == 256u && job_ls <= SPU_LS_SIZE - 256u && eal <= 0xDFFFFF00u);
    const int is_edge = is_256 && acv_is_edgegeom_desc(ctx->ls + job_ls);
    if (!acv_jq_backoff_on() || g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag || g_yz_lockstep_on) {
        if (is_edge) acv_jqn_ext_push(ctx->ls + job_ls, size, acv_jq_port_spurs_idle(vm_base + eal));
        return 0;
    }
    if (acv_jq_native_on() && is_256) {
        const uint8_t* port_p = vm_base + eal;
        uint8_t lock = 0u;
        int struct_ok = acv_jq_port_structural_ok(port_p, size, &lock);
        if (struct_ok && lock != 0u) {
            for (int k = 0; k < 256 && struct_ok && lock != 0u; k++) {
                ACV_PAUSE();
                struct_ok = acv_jq_port_structural_ok(port_p, size, &lock);
            }
            if (struct_ok && lock != 0u && is_edge) {
                /* Never split an EdgeGeom batch across SPURS and native on a
                 * transient Port2 lock: return EAGAIN so 0xB6A0 flushes, syncs,
                 * and retries cleanly in FIFO push order (Issue #21). */
                ctx->gpr[3] = spu_splat_u32(0x80410A01u);
                return 1;
            }
        }
        if (struct_ok && lock == 0u) {
            if (!acv_jq_port_spurs_idle(port_p)) {
                for (int k = 0; k < 64 && !acv_jq_port_spurs_idle(port_p); k++) ACV_PAUSE();
                if (!acv_jq_port_spurs_idle(port_p)) {
                    /* An earlier fallback job is still running on SPURS Port2:
                     * return EAGAIN so 0xB6A0 drains Port2TrySync before any
                     * faster native job can overtake it on the EdgeGeom ring. */
                    ctx->gpr[3] = spu_splat_u32(0x80410A01u);
                    return 1;
                }
            }
            /* 1 = taken, 2 = the native queue is at its depth: wait a little, as below, then EAGAIN. */
            int rc = acv_jqn_submit(ctx->ls + job_ls, size);
            if (rc == 2) {
                for (int k = 0; k < 64; k++) ACV_PAUSE();
                rc = acv_jqn_submit(ctx->ls + job_ls, size);
                if (rc == 2 && acv_jqn_wait_space(500u)) rc = acv_jqn_submit(ctx->ls + job_ls, size);
            }
            if (rc) {
                ctx->gpr[3] = spu_splat_u32(rc == 1 ? 0u : 0x80410A01u);
                return 1;
            }
        }
        /* Falling back to the SPURS JobQueue while native jobs are in flight:
         * drain all earlier native jobs first so the SPURS worker cannot race
         * them on the shared EdgeGeom ring allocator or deadlock s_alloc_lock. */
        while (acv_jqn_outstanding() > 0) acv_jqn_wait_drained(500u);
    }
    if (!spu_coh_is_reserved(eal)) {
        if (is_edge) acv_jqn_ext_push(ctx->ls + job_ls, size, acv_jq_port_spurs_idle(vm_base + eal));
        return 0;
    }

    const uint8_t* p = vm_base + eal;
    if (!acv_jq_push_would_eagain(p, size)) {
        if (is_edge) acv_jqn_ext_push(ctx->ls + job_ls, size, acv_jq_port_spurs_idle(p));
        return 0;
    }

    unsigned spin = 16u;
    for (int i = 0; i < 64; i++) {
        for (unsigned k = 0; k < spin; k++) ACV_PAUSE();
        if (!acv_jq_push_would_eagain(p, size)) {
            if (is_edge) acv_jqn_ext_push(ctx->ls + job_ls, size, acv_jq_port_spurs_idle(p));
            return 0; /* space opened! run lifted 0x12F90 */
        }
        if (g_spu_goto_slow || g_yz_lockstep_on || (ctx->event_status & ctx->event_mask)) {
            if (is_edge) acv_jqn_ext_push(ctx->ls + job_ls, size, acv_jq_port_spurs_idle(p));
            return 0;
        }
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
    if (memcmp(&got_cur, &p->cur_qw, 16) != 0) { diff = 1; why = "LS[0x16790]"; }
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
#elif defined(_WIN32)
    __declspec(dllimport) unsigned long long __stdcall GetTickCount64(void);
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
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
    r[14] = r[85];
    r[13] = spu_il(128);
    r[3]  = spu_splat_u32(0);
    r[82] = spu_il(1);
    r[78] = r78;
    r[73] = spu_il(2);
    r[9]  = spu_shlqbyi(r11, 4);
    r[74] = spu_il(512);
    r[83] = r[86];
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
    if (r[84]._u32[0] != ACV_LINE_LS || r[86]._u32[0] != ACV_STATE_LS) return 0;
    if (ctx->mfc_eah != 0) return 0;

    const u128 old_line = acv_ls_get128(ctx->ls, ACV_LINE_LS);
    const u128 state = acv_ls_get128(ctx->ls, ACV_STATE_LS);
    const uint32_t line_ea = old_line._u32[3] & ~127u;
    if (line_ea < 0x10000u) return 0;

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
    const uint32_t lsa_raw = r[85]._u32[0];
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
        } else if (acv_loop_fast_get_on() && !ctx->policy_mode && !g_yz_lockstep_on &&
                   !(ctx->event_mask & 1u) && blk >= 0x10000u && blk <= 0xCFFFFF80u &&
                   !(lsa & 15u) && lsa + 128u <= SPU_LS_SIZE) {
            if (!skip) memcpy(ctx->ls + lsa, vm_base + blk, 128u);
            ctx->mfc_tag_status = 1u;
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
    /* Must not touch ring control/state/segment/buf/done region 0x166E0..0x16A10. */
    if (lsa < 0x16A10u && lsa + sz > ACV_SEG_LS) return 0;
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
        if (p->get_eal < 0x10000u) return 0;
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
    case 14:
    case 15: {
        const u128 d0 = acv_ls_get128(ls, p->dirty_base);
        acv_ls_put128(ls, p->dirty_base, spu_ori(d0, 16));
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
    const int fast_get = acv_loop_fast_get_on() && vm_base &&
        (g_spu_ch_diag_gen == gen && !g_spu_ch_diag) &&
        !ctx->policy_mode && !(ctx->event_mask & 0x1u) && !g_yz_lockstep_on;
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
            if (__builtin_expect(fast_get && p.get_eal < 0xD0000000u &&
                                 p.get_size <= 0xD0000000u - p.get_eal, 1)) {
                memcpy(ctx->ls + (p.get_lsa & SPU_LS_MASK), vm_base + p.get_eal, p.get_size);
                ctx->mfc_tag_status = 1u;
            } else if (one) {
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
 * 5. acv_hook_spu1_flush_vp (0x00009D50) -- VP constant-group diff & flush
 *
 * Hot path (~95% of draw calls where VP ucode at state+1152 matches shadow at
 * dirty+2912): replaces 32x 128-byte scalar-lifted SPU diff/store loops with
 * SSE2 128-byte comparisons (skipping shadow writes when unchanged), then
 * checks the NV4097_SET_TRANSFORM_TIMEOUT (0x00041FF8) word at state+12592.
 * Falls back cleanly (returns 0) whenever VP ucode changed or bounds fail.
 * ============================================================================ */
static int acv_spu1_flush_vp_mode(void)
{
    static int m = -1;
    PS3_KNOB(m, ps3_env_int("ACV_SPU_FLUSH_VP", 1));
    return m;
}

static unsigned acv_spu1_flush_vp_every(void)
{
    static int e = -1;
    PS3_KNOB(e, ps3_env_int("ACV_SPU_FLUSH_VP_EVERY", 16));
    return e > 0 ? (unsigned)e : 1u;
}

typedef struct acv_vp_check {
    int checking;
    spu_context* shadow;
    unsigned long long count, n, miss, prints;
} acv_vp_check;
ACV_DEF_TLS(acv_vp_check, t_acv_vp, acv_vp_tls)

static inline int acv_ranges_overlap(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1)
{
    return a0 < b1 && b0 < a1;
}

static void acv_spu1_flush_vp_exec(uint8_t* ls, uint32_t gcm_ctx,
                                   uint32_t state_base, uint32_t dirty_base)
{
    uint32_t cur = acv_be32(ls + gcm_ctx + 8u);
    const uint32_t n_dirty_raw = acv_be32(ls + dirty_base + 64u);
    if (n_dirty_raw != 0u) {
        /* Clear the entire 16-byte dirty count quadword (matches spu_il(0) store). */
        memset(ls + dirty_base + 64u, 0, 16u);
        const uint32_t clamped = n_dirty_raw > 256u ? 256u : n_dirty_raw;
        const uint32_t n_groups = (clamped + 7u) >> 3;
        const uint32_t cur_aligned = (cur + 15u) & ~15u;
        if (cur_aligned != cur) {
            memset(ls + cur, 0, cur_aligned - cur);
            cur = cur_aligned;
        }
        const uint8_t* src = ls + state_base + 1232u;
        uint8_t* dst = ls + dirty_base + 2944u;
        for (uint32_t g = 0u; g < n_groups; g++, src += 128u, dst += 128u) {
#if defined(__SSE2__)
            __m128i s0 = _mm_loadu_si128((const __m128i*)(src + 0));
            __m128i s1 = _mm_loadu_si128((const __m128i*)(src + 16));
            __m128i s2 = _mm_loadu_si128((const __m128i*)(src + 32));
            __m128i s3 = _mm_loadu_si128((const __m128i*)(src + 48));
            __m128i s4 = _mm_loadu_si128((const __m128i*)(src + 64));
            __m128i s5 = _mm_loadu_si128((const __m128i*)(src + 80));
            __m128i s6 = _mm_loadu_si128((const __m128i*)(src + 96));
            __m128i s7 = _mm_loadu_si128((const __m128i*)(src + 112));
            __m128i d = _mm_xor_si128(s0, _mm_loadu_si128((const __m128i*)(dst + 0)));
            d = _mm_or_si128(d, _mm_xor_si128(s1, _mm_loadu_si128((const __m128i*)(dst + 16))));
            d = _mm_or_si128(d, _mm_xor_si128(s2, _mm_loadu_si128((const __m128i*)(dst + 32))));
            d = _mm_or_si128(d, _mm_xor_si128(s3, _mm_loadu_si128((const __m128i*)(dst + 48))));
            d = _mm_or_si128(d, _mm_xor_si128(s4, _mm_loadu_si128((const __m128i*)(dst + 64))));
            d = _mm_or_si128(d, _mm_xor_si128(s5, _mm_loadu_si128((const __m128i*)(dst + 80))));
            d = _mm_or_si128(d, _mm_xor_si128(s6, _mm_loadu_si128((const __m128i*)(dst + 96))));
            d = _mm_or_si128(d, _mm_xor_si128(s7, _mm_loadu_si128((const __m128i*)(dst + 112))));
            if (_mm_movemask_epi8(_mm_cmpeq_epi8(d, _mm_setzero_si128())) != 0xFFFF) {
                _mm_storeu_si128((__m128i*)(dst + 0),   s0);
                _mm_storeu_si128((__m128i*)(dst + 16),  s1);
                _mm_storeu_si128((__m128i*)(dst + 32),  s2);
                _mm_storeu_si128((__m128i*)(dst + 48),  s3);
                _mm_storeu_si128((__m128i*)(dst + 64),  s4);
                _mm_storeu_si128((__m128i*)(dst + 80),  s5);
                _mm_storeu_si128((__m128i*)(dst + 96),  s6);
                _mm_storeu_si128((__m128i*)(dst + 112), s7);
                uint8_t* out = ls + cur;
                memset(out, 0, 8u);
                acv_put_be32(out + 8u, 0x00841EFCu);
                acv_put_be32(out + 12u, g << 3);
                _mm_storeu_si128((__m128i*)(out + 16),  s0);
                _mm_storeu_si128((__m128i*)(out + 32),  s1);
                _mm_storeu_si128((__m128i*)(out + 48),  s2);
                _mm_storeu_si128((__m128i*)(out + 64),  s3);
                _mm_storeu_si128((__m128i*)(out + 80),  s4);
                _mm_storeu_si128((__m128i*)(out + 96),  s5);
                _mm_storeu_si128((__m128i*)(out + 112), s6);
                _mm_storeu_si128((__m128i*)(out + 128), s7);
                cur += 144u;
            }
#else
            if (memcmp(src, dst, 128u) != 0) {
                memcpy(dst, src, 128u);
                uint8_t* out = ls + cur;
                memset(out, 0, 8u);
                acv_put_be32(out + 8u, 0x00841EFCu);
                acv_put_be32(out + 12u, g << 3);
                memcpy(out + 16u, src, 128u);
                cur += 144u;
            }
#endif
        }
        acv_put_be32(ls + gcm_ctx + 8u, cur);
    }

    /* Check NV4097_SET_TRANSFORM_TIMEOUT (0x00041FF8): 16B compare of {be32(state+12592), 0, 0, 0} vs dirty+2928 */
    {
        uint8_t want[16];
        memcpy(want, ls + state_base + 12592u, 4u);
        memset(want + 4u, 0, 12u);
        uint8_t* sh = ls + dirty_base + 2928u;
        if (memcmp(sh, want, 16u) != 0) {
            memcpy(sh, want, 16u);
            acv_put_be32(ls + cur, 0x00041FF8u);
            memcpy(ls + cur + 4u, want, 4u);
            cur += 8u;
            acv_put_be32(ls + gcm_ctx + 8u, cur);
        }
    }
}

int acv_hook_spu1_flush_vp(spu_context* ctx)
{
    const int mode = acv_spu1_flush_vp_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx)
        return 0;
    acv_vp_check* vc = (mode == 2) ? acv_vp_tls() : acv_vp_tls_peek();
    if (__builtin_expect(vc && vc->checking, 0))
        return 0;

    const uint32_t gcm_ctx = ctx->gpr[3]._u32[0];
    const uint32_t wrap    = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u)
        return 0;
    if ((gcm_ctx & 3u) != 0u || gcm_ctx > SPU_LS_SIZE - 16u)
        return 0;

    uint8_t* const ls = ctx->ls;
    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if (((state_base | dirty_base) & 15u) != 0u)
        return 0;
    if (state_base > SPU_LS_SIZE - 12608u || dirty_base > SPU_LS_SIZE - 7040u)
        return 0;

    /* Track whether VP ucode changed: even when ucode changed, flushing VP constants
     * and 0x00041FF8 first clears dirty+64 so lifted 0x9D50 skips its 32x128B scalar
     * diff loop and only emits the VP ucode in exact original GCM FIFO order. */
    const int ucode_changed = (memcmp(ls + state_base + 1152u, ls + dirty_base + 2912u, 16u) != 0);

    const uint32_t n_dirty_raw = acv_be32(ls + dirty_base + 64u);
    if ((int32_t)n_dirty_raw < 0)
        return 0;
    const uint32_t n_groups = n_dirty_raw ? (((n_dirty_raw > 256u ? 256u : n_dirty_raw) + 7u) >> 3) : 0u;

    const uint32_t cur = acv_be32(ls + gcm_ctx + 8u);
    if ((cur & 3u) != 0u || cur >= SPU_LS_SIZE)
        return 0;
    const uint32_t cur_aligned = (cur + 15u) & ~15u;
    const uint32_t worst_end = (n_dirty_raw ? (cur_aligned + n_groups * 144u) : cur) + 8u;
    if (worst_end > SPU_LS_SIZE || worst_end < cur)
        return 0;

    if (acv_ranges_overlap(state_base, state_base + 12608u, dirty_base, dirty_base + 7040u) ||
        acv_ranges_overlap(cur, worst_end, gcm_ctx, gcm_ctx + 16u) ||
        acv_ranges_overlap(cur, worst_end, state_base, state_base + 12608u) ||
        acv_ranges_overlap(cur, worst_end, dirty_base, dirty_base + 7040u))
        return 0;

    if (__builtin_expect(mode == 2, 0) && vc && (++vc->count % acv_spu1_flush_vp_every()) == 0u) {
        if (!vc->shadow) {
            vc->shadow = (spu_context*)ACV_HOOK_MALLOC(sizeof(spu_context));
        }
        if (vc->shadow) {
            spu_context* ref = vc->shadow;
            memcpy(ref, ctx, sizeof(spu_context));
            ref->ls = ref->ls_store;
            if (ctx->ls != ctx->ls_store)
                memcpy(ref->ls_store, ctx->ls, SPU_LS_SIZE);
            ref->host_depth = 1;
            ref->drain_ret_pc = 0;

            acv_spu1_flush_vp_exec(ls, gcm_ctx, state_base, dirty_base);

            vc->checking = 1;
            if (ucode_changed) {
                spu_0001_at_01A20380_spu_func_00009D50(ctx);
            }
            spu_0001_at_01A20380_spu_func_00009D50(ref);
            vc->checking = 0;

            const uint32_t sp = ctx->gpr[1]._u32[0];
            const uint32_t lo = (sp >= 0x80u) ? (sp - 0x80u) : 0u;
            const uint32_t hi = (sp <= SPU_LS_SIZE - 0x20u) ? (sp + 0x20u) : SPU_LS_SIZE;
            uint32_t bad = ~0u;
            for (uint32_t a = 0u; a < SPU_LS_SIZE; a += 16u) {
                if (a + 16u > lo && a < hi) continue;
                if (memcmp(ls + a, ref->ls + a, 16u) != 0) { bad = a; break; }
            }
            vc->n++;
            if (bad != ~0u) {
                vc->miss++;
                if (vc->prints < 8u) {
                    vc->prints++;
                    fprintf(stderr,
                            "[acv-spu1-vp] MISMATCH #%llu at LS 0x%05X (cur=0x%X n_dirty=%u uc=%d)\n"
                            "  got: %08X %08X %08X %08X\n"
                            "  ref: %08X %08X %08X %08X\n",
                            vc->miss, bad, cur, n_dirty_raw, ucode_changed,
                            acv_be32(ls + bad), acv_be32(ls + bad + 4),
                            acv_be32(ls + bad + 8), acv_be32(ls + bad + 12),
                            acv_be32(ref->ls + bad), acv_be32(ref->ls + bad + 4),
                            acv_be32(ref->ls + bad + 8), acv_be32(ref->ls + bad + 12));
                    fflush(stderr);
                }
            } else if ((vc->n & (vc->n - 1)) == 0 && vc->n >= 64) {
                fprintf(stderr, "[acv-spu1-vp] spu=%u check: %llu compared, %llu mismatches\n",
                        ctx->spu_id, vc->n, vc->miss);
                fflush(stderr);
            }
            return 1;
        }
    }

    acv_spu1_flush_vp_exec(ls, gcm_ctx, state_base, dirty_base);
    return ucode_changed ? 0 : 1;
}

/* ============================================================================
 * 6. acv_hook_spu1_flush_rs (0x00006680) -- alpha/stencil render-state flush
 *
 * Pure leaf LS-to-LS diff of 11 alpha/stencil state groups at state+10320 vs
 * shadow at dirty+208. Emits up to 120 bytes of GCM commands to *gcm_ctx.cur.
 * ============================================================================ */
static int acv_spu1_flush_rs_mode(void)
{
    static int m = -1;
    PS3_KNOB(m, ps3_env_int("ACV_SPU_FLUSH_RS", 1));
    return m;
}

static unsigned acv_spu1_flush_rs_every(void)
{
    static int e = -1;
    PS3_KNOB(e, ps3_env_int("ACV_SPU_FLUSH_RS_EVERY", 16));
    return e > 0 ? (unsigned)e : 1u;
}

typedef struct acv_rs_check {
    int checking;
    spu_context* shadow;
    unsigned long long count, n, miss, prints;
} acv_rs_check;
ACV_DEF_TLS(acv_rs_check, t_acv_rs, acv_rs_tls)

ACV_INLINE u128 acv_make_u128(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    u128 v;
    v._u32[0] = w0;
    v._u32[1] = w1;
    v._u32[2] = w2;
    v._u32[3] = w3;
    return v;
}

ACV_INLINE int acv_u128_ne(u128 a, u128 b)
{
    return ((a._u32[0] ^ b._u32[0]) | (a._u32[1] ^ b._u32[1]) |
            (a._u32[2] ^ b._u32[2]) | (a._u32[3] ^ b._u32[3])) != 0u;
}

ACV_INLINE uint8_t acv_shufb1(const uint8_t* tbl16, uint8_t sel)
{
    if (sel & 0x80u)
        return (sel < 0xC0u) ? 0u : ((sel < 0xE0u) ? 0xFFu : 0x80u);
    return tbl16[sel & 0xFu];
}

ACV_INLINE uint32_t acv_stencil_op(const uint8_t* lut_hi, const uint8_t* lut_lo, uint32_t w)
{
    const uint8_t sel = (uint8_t)(w & 0xFFu);
    return ((uint32_t)acv_shufb1(lut_hi, sel) << 8) | (uint32_t)acv_shufb1(lut_lo, sel);
}

static void acv_spu1_flush_rs_exec(uint8_t* ls, uint32_t gcm_ctx,
                                   uint32_t state_base, uint32_t dirty_base,
                                   uint32_t cur0)
{
    uint8_t* const dp0 = ls + dirty_base;
    if (acv_be32(dp0) == 0u)
        return;

    /* Clear bit 1 in all 4 words of LS[dirty_base + 0] (matches spu_andc(..., 2)). */
    dp0[3]  &= (uint8_t)~2u;
    dp0[7]  &= (uint8_t)~2u;
    dp0[11] &= (uint8_t)~2u;
    dp0[15] &= (uint8_t)~2u;

    const uint32_t sb  = state_base + 10320u;
    const uint32_t d80 = dirty_base + 80u;
    const uint32_t sh  = dirty_base + 208u;

    const u128 q10 = acv_ls_get128(ls, sb + 0x10u);
    const u128 q20 = acv_ls_get128(ls, sb + 0x20u);
    const u128 q30 = acv_ls_get128(ls, sb + 0x30u);
    const u128 q40 = acv_ls_get128(ls, sb + 0x40u);
    const u128 q50 = acv_ls_get128(ls, sb + 0x50u);
    const u128 q60 = acv_ls_get128(ls, sb + 0x60u);

    const u128 d0  = acv_make_u128(q10._u32[2] & 1u, 0u, 0u, 0u);
    const u128 d1  = acv_make_u128(q20._u32[0], 0u, 0u, 0u);
    const u128 d2  = acv_make_u128(q20._u32[1], 0u, 0u, 0u);
    const u128 d3  = acv_make_u128(q20._u32[2], 0u, 0u, 0u);
    const u128 d4  = acv_make_u128(q10._u32[3], 0u, 0u, 0u);
    const u128 d5  = acv_make_u128(q20._u32[3], q30._u32[0], q30._u32[1], 0u);
    const u128 d6  = acv_make_u128(q30._u32[3], q40._u32[0], q40._u32[1], 0u);
    const u128 d7  = acv_make_u128(q30._u32[2], 0u, 0u, 0u);
    const u128 d8  = acv_make_u128(q40._u32[2], q40._u32[3], q50._u32[0], 0u);
    const u128 d9  = acv_make_u128(q50._u32[2], q50._u32[3], q60._u32[0], 0u);
    const u128 d10 = acv_make_u128(q50._u32[1], 0u, 0u, 0u);

    /* Always mirror d4 & d5 into dirty_base+80 (0x6708..0x670C). */
    acv_ls_put128(ls, d80 + 0x00u, d4);
    acv_ls_put128(ls, d80 + 0x10u, d5);

    const int alpha_on = (d0._u32[0] != 0u);
    const int fsten_on = (d2._u32[0] != 0u);
    const int bsten_on = (d3._u32[0] != 0u);

    uint32_t cur = cur0;

    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x00u), d0)) {
        acv_ls_put128(ls, sh + 0x00u, d0);
        acv_put_be32(ls + cur + 0u, 0x00040A74u);
        acv_put_be32(ls + cur + 4u, d0._u32[0]);
        cur += 8u;
    }
    if (alpha_on && acv_u128_ne(acv_ls_get128(ls, sh + 0x10u), d1)) {
        acv_ls_put128(ls, sh + 0x10u, d1);
        acv_put_be32(ls + cur + 0u, 0x00040A70u);
        acv_put_be32(ls + cur + 4u, d1._u32[0]);
        cur += 8u;
    }
    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x20u), d2)) {
        acv_ls_put128(ls, sh + 0x20u, d2);
        acv_put_be32(ls + cur + 0u, 0x00040328u);
        acv_put_be32(ls + cur + 4u, d2._u32[0]);
        cur += 8u;
    }
    if (fsten_on && acv_u128_ne(acv_ls_get128(ls, sh + 0x30u), d3)) {
        acv_ls_put128(ls, sh + 0x30u, d3);
        acv_put_be32(ls + cur + 0u, 0x00040348u);
        acv_put_be32(ls + cur + 4u, d3._u32[0]);
        cur += 8u;
    }
    if (alpha_on && acv_u128_ne(acv_ls_get128(ls, sh + 0x40u), d4)) {
        acv_ls_put128(ls, sh + 0x40u, d4);
        acv_put_be32(ls + cur + 0u, 0x00040A6Cu);
        acv_put_be32(ls + cur + 4u, d4._u32[0] + 512u);
        cur += 8u;
    }
    if (fsten_on) {
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0x50u), d5)) {
            acv_ls_put128(ls, sh + 0x50u, d5);
            acv_put_be32(ls + cur + 0u,  0x000C0330u);
            acv_put_be32(ls + cur + 4u,  d5._u32[0] + 512u);
            acv_put_be32(ls + cur + 8u,  d5._u32[1]);
            acv_put_be32(ls + cur + 12u, d5._u32[2]);
            cur += 16u;
        }
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0x60u), d6)) {
            const uint8_t* lut_hi = ls + 0x16090u;
            const uint8_t* lut_lo = ls + 0x160A0u;
            acv_ls_put128(ls, sh + 0x60u, d6);
            acv_put_be32(ls + cur + 0u,  0x000C033Cu);
            acv_put_be32(ls + cur + 4u,  acv_stencil_op(lut_hi, lut_lo, d6._u32[0]));
            acv_put_be32(ls + cur + 8u,  acv_stencil_op(lut_hi, lut_lo, d6._u32[1]));
            acv_put_be32(ls + cur + 12u, acv_stencil_op(lut_hi, lut_lo, d6._u32[2]));
            cur += 16u;
        }
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0x70u), d7)) {
            acv_ls_put128(ls, sh + 0x70u, d7);
            acv_put_be32(ls + cur + 0u, 0x0004032Cu);
            acv_put_be32(ls + cur + 4u, d7._u32[0]);
            cur += 8u;
        }
    }
    if (bsten_on) {
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0x80u), d8)) {
            acv_ls_put128(ls, sh + 0x80u, d8);
            acv_put_be32(ls + cur + 0u,  0x000C0350u);
            acv_put_be32(ls + cur + 4u,  d8._u32[0] + 512u);
            acv_put_be32(ls + cur + 8u,  d8._u32[1]);
            acv_put_be32(ls + cur + 12u, d8._u32[2]);
            cur += 16u;
        }
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0x90u), d9)) {
            const uint8_t* lut_hi = ls + 0x16090u;
            const uint8_t* lut_lo = ls + 0x160A0u;
            acv_ls_put128(ls, sh + 0x90u, d9);
            acv_put_be32(ls + cur + 0u,  0x000C035Cu);
            acv_put_be32(ls + cur + 4u,  acv_stencil_op(lut_hi, lut_lo, d9._u32[0]));
            acv_put_be32(ls + cur + 8u,  acv_stencil_op(lut_hi, lut_lo, d9._u32[1]));
            acv_put_be32(ls + cur + 12u, acv_stencil_op(lut_hi, lut_lo, d9._u32[2]));
            cur += 16u;
        }
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0xA0u), d10)) {
            acv_ls_put128(ls, sh + 0xA0u, d10);
            acv_put_be32(ls + cur + 0u, 0x0004034Cu);
            acv_put_be32(ls + cur + 4u, d10._u32[0]);
            cur += 8u;
        }
    }

    if (cur != cur0)
        acv_put_be32(ls + gcm_ctx + 8u, cur);
}

int acv_hook_spu1_flush_rs(spu_context* ctx)
{
    const int mode = acv_spu1_flush_rs_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx)
        return 0;
    acv_rs_check* rc = (mode == 2) ? acv_rs_tls() : acv_rs_tls_peek();
    if (__builtin_expect(rc && rc->checking, 0))
        return 0;

    const uint32_t gcm_ctx = ctx->gpr[3]._u32[0];
    const uint32_t wrap    = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u)
        return 0;
    if ((gcm_ctx & 3u) != 0u || gcm_ctx > SPU_LS_SIZE - 16u)
        return 0;

    uint8_t* const ls = ctx->ls;
    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if (((state_base | dirty_base) & 15u) != 0u)
        return 0;
    if (state_base > SPU_LS_SIZE - 10432u || dirty_base > SPU_LS_SIZE - 384u)
        return 0;

    const uint32_t cur = acv_be32(ls + gcm_ctx + 8u);
    if ((cur & 3u) != 0u || cur > SPU_LS_SIZE - 120u)
        return 0;
    const uint32_t worst_end = cur + 120u;

    if (acv_ranges_overlap(state_base + 10320u, state_base + 10432u, dirty_base, dirty_base + 384u) ||
        acv_ranges_overlap(gcm_ctx, gcm_ctx + 16u, dirty_base, dirty_base + 384u) ||
        acv_ranges_overlap(cur, worst_end, gcm_ctx, gcm_ctx + 16u) ||
        acv_ranges_overlap(cur, worst_end, state_base + 10320u, state_base + 10432u) ||
        acv_ranges_overlap(cur, worst_end, dirty_base, dirty_base + 384u) ||
        acv_ranges_overlap(cur, worst_end, 0x16090u, 0x160B0u))
        return 0;

    if (__builtin_expect(mode == 2, 0) && rc && (++rc->count % acv_spu1_flush_rs_every()) == 0u) {
        if (!rc->shadow)
            rc->shadow = (spu_context*)ACV_HOOK_MALLOC(sizeof(spu_context));
        if (rc->shadow) {
            spu_context* ref = rc->shadow;
            memcpy(ref, ctx, sizeof(spu_context));
            ref->ls = ref->ls_store;
            if (ctx->ls != ctx->ls_store)
                memcpy(ref->ls_store, ctx->ls, SPU_LS_SIZE);
            ref->host_depth = 1;
            ref->drain_ret_pc = 0;

            acv_spu1_flush_rs_exec(ls, gcm_ctx, state_base, dirty_base, cur);

            rc->checking = 1;
            spu_0001_at_01A20380_spu_func_00006680(ref);
            rc->checking = 0;

            uint32_t bad = ~0u;
            for (uint32_t a = 0u; a < SPU_LS_SIZE; a += 16u) {
                if (memcmp(ls + a, ref->ls + a, 16u) != 0) { bad = a; break; }
            }
            rc->n++;
            if (bad != ~0u) {
                rc->miss++;
                if (rc->prints < 8u) {
                    rc->prints++;
                    fprintf(stderr,
                            "[acv-spu1-rs] MISMATCH #%llu at LS 0x%05X (cur=0x%X)\n"
                            "  got: %08X %08X %08X %08X\n"
                            "  ref: %08X %08X %08X %08X\n",
                            rc->miss, bad, cur,
                            acv_be32(ls + bad), acv_be32(ls + bad + 4),
                            acv_be32(ls + bad + 8), acv_be32(ls + bad + 12),
                            acv_be32(ref->ls + bad), acv_be32(ref->ls + bad + 4),
                            acv_be32(ref->ls + bad + 8), acv_be32(ref->ls + bad + 12));
                    fflush(stderr);
                }
            } else if ((rc->n & (rc->n - 1)) == 0 && rc->n >= 64) {
                fprintf(stderr, "[acv-spu1-rs] spu=%u check: %llu compared, %llu mismatches\n",
                        ctx->spu_id, rc->n, rc->miss);
                fflush(stderr);
            }
            return 1;
        }
    }

    acv_spu1_flush_rs_exec(ls, gcm_ctx, state_base, dirty_base, cur);
    return 1;
}

/* ============================================================================
 * 7. acv_hook_spu1_flush_tex (0x00008128) -- texture & sampler state flush
 *
 * Pure leaf LS-to-LS diff of 16 fragment texture units + 4 vertex texture units
 * against shadow table at dirty+608. Emits up to 1344 bytes of GCM commands.
 * ============================================================================ */
static int acv_spu1_flush_tex_mode(void)
{
    static int m = -1;
    PS3_KNOB(m, ps3_env_int("ACV_SPU_FLUSH_TEX", 1));
    return m;
}

static unsigned acv_spu1_flush_tex_every(void)
{
    static int e = -1;
    PS3_KNOB(e, ps3_env_int("ACV_SPU_FLUSH_TEX_EVERY", 16));
    return e > 0 ? (unsigned)e : 1u;
}

typedef struct acv_tex_check {
    int checking;
    spu_context* shadow;
    unsigned long long count, n, miss, prints;
} acv_tex_check;
ACV_DEF_TLS(acv_tex_check, t_acv_tex, acv_tex_tls)

static void acv_spu1_flush_tex_exec(uint8_t* ls, uint32_t gcm_ctx,
                                    uint32_t state_base, uint32_t dirty_base)
{
    const uint32_t frag_dirty = acv_be32(ls + dirty_base + 0x10u);
    const uint32_t vert_dirty = acv_be32(ls + dirty_base + 0x20u);
    if (frag_dirty == 0u && vert_dirty == 0u)
        return;

    const uint32_t cur0 = acv_be32(ls + gcm_ctx + 8u);
    uint32_t cur = cur0;
    int r34_nz = 0;

    const uint8_t* const lut_160B0 = ls + 0x160B0u;
    const uint8_t* const lut_160C0 = ls + 0x160C0u;
    const uint8_t* const lut_160D0 = ls + 0x160D0u;
    const uint8_t* const lut_160E0 = ls + 0x160E0u;
    const uint8_t* const lut_160F0 = ls + 0x160F0u;
    const uint8_t* const lut_16100 = ls + 0x16100u;

    if (frag_dirty != 0u) {
        memset(ls + dirty_base + 0x10u, 0, 16u);
        uint32_t im = state_base + 240u;
        uint32_t sm = state_base + 10672u;
        uint32_t sh = dirty_base + 608u;
        uint32_t m36 = 6684u; /* 0x1A1C */
        uint32_t m39 = 6208u; /* 0x1840 */

        for (uint32_t i = 0u; i < 16u; i++, im += 32u, sm += 96u, sh += 96u, m36 += 32u, m39 += 4u) {
            const u128 im0 = acv_ls_get128(ls, im + 0x00u);
            const u128 im1 = acv_ls_get128(ls, im + 0x10u);
            const u128 sm0 = acv_ls_get128(ls, sm + 0x00u);
            const u128 sm1 = acv_ls_get128(ls, sm + 0x10u);
            const u128 sm2 = acv_ls_get128(ls, sm + 0x20u);
            const u128 sm5 = acv_ls_get128(ls, sm + 0x50u);

            const u128 sh3 = acv_ls_get128(ls, sh + 0x30u);
            if (sh3._u32[0] == im0._u32[0])
                r34_nz = 1;

            /* v0: ADDRESS (0x8710) */
            const u128 v0 = acv_make_u128(
                ((sm0._u32[0] & 0xFFu) << 24) | ((sm0._u32[1] & 0xFFu) << 16) |
                ((sm0._u32[2] & 0xFFu) << 8)  | (im0._u32[0] & 0xFFu),
                sm5._u32[0], sm5._u32[1], 0u);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x00u), v0)) {
                acv_ls_put128(ls, sh + 0x00u, v0);
                const uint32_t t0 = acv_shufb1(lut_160F0, (uint8_t)(v0._u32[0] >> 24));
                const uint32_t t1 = acv_shufb1(lut_160F0, (uint8_t)(v0._u32[0] >> 16));
                const uint32_t t2 = acv_shufb1(lut_160F0, (uint8_t)(v0._u32[0] >> 8));
                const uint32_t r2 = v0._u32[0] & 0xFFu;
                const uint32_t r64 = acv_shufb1(lut_16100, (uint8_t)v0._u32[1]);
                const uint32_t w = t0 | (t1 << 8) | (r2 << 12) | (t2 << 16) |
                                   ((v0._u32[2] & 0xFFu) << 20) | (r64 << 28);
                acv_put_be32(ls + cur + 0u, 0x00040000u | (m36 - 20u));
                acv_put_be32(ls + cur + 4u, w);
                cur += 8u;
            }

            /* v1: FILTER (0x87E8) */
            const uint32_t im0_b5 = (im0._u32[1] >> 16) & 0xFFu;
            const uint32_t b0 = sm1._u32[0] & 0xFFu;
            const uint32_t b1 = (im0_b5 != 1u) ? ((sm1._u32[2] + 7u) & 0xFFu) : (sm1._u32[1] & 0xFFu);
            const uint32_t b2 = (sm1._u32[3] >> 8) & 0xFFu;
            const u128 v1 = acv_make_u128((b0 << 24) | (b1 << 16) | (b2 << 8), sm1._u32[3], 0u, 0u);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x10u), v1)) {
                acv_ls_put128(ls, sh + 0x10u, v1);
                const uint32_t b_min  = acv_shufb1(lut_160C0, (uint8_t)(v1._u32[0] >> 16));
                const uint32_t b_conv = acv_shufb1(lut_160D0, (uint8_t)(v1._u32[0] >> 24));
                const uint32_t b_mag  = acv_shufb1(lut_160B0, (uint8_t)(v1._u32[0] >> 24));
                const uint32_t lod    = spu_cflts(v1, 165)._u32[1] & 0x1FFFu;
                const uint32_t w = lod | (b_conv << 13) | (b_min << 16) | (b_mag << 24);
                acv_put_be32(ls + cur + 0u, 0x00040000u | (m36 - 8u));
                acv_put_be32(ls + cur + 4u, w);
                cur += 8u;
            }

            /* v2: CONTROL0 (0x88A8) */
            const uint32_t v2w0 = ((sm5._u32[2] != 0u) ? 0x100u : 0u) | ((im1._u32[2] != 0u) ? 1u : 0u);
            const u128 v2 = acv_make_u128(v2w0, sm2._u32[0], sm2._u32[1], sm2._u32[2]);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x20u), v2)) {
                acv_ls_put128(ls, sh + 0x20u, v2);
                const uint32_t r72 = acv_shufb1(lut_160E0, (uint8_t)((v2._u32[3] - 1u) & 0xBFu));
                const uint32_t w = (r72 << 4) | (((v2._u32[2] << 8) & 0xFFFFu) << 7) |
                                   (((v2._u32[0] >> 8) & 0xFFu) << 2) | ((v2._u32[1] << 8) << 19) |
                                   ((v2._u32[0] & 1u) << 31);
                acv_put_be32(ls + cur + 0u, 0x00040000u | (m36 - 16u));
                acv_put_be32(ls + cur + 4u, w);
                cur += 8u;
            }

            /* v3/v4: OFFSET + FORMAT + IMAGE_RECT + CONTROL3 + CONTROL1 (0x84C0) */
            if (im1._u32[2] != 0u &&
                (acv_u128_ne(sh3, im0) || acv_u128_ne(acv_ls_get128(ls, sh + 0x40u), im1))) {
                acv_ls_put128(ls, sh + 0x30u, im0);
                acv_ls_put128(ls, sh + 0x40u, im1);
                const uint8_t* const ib = ls + im;
                const uint32_t fmt = (((uint32_t)ib[18] + 1u) | 8u) |
                                     ((uint32_t)ib[7] << 2) | ((uint32_t)ib[6] << 4) |
                                     ((uint32_t)ib[4] << 8) | ((uint32_t)ib[5] << 16);
                const uint32_t depth16 = ((uint32_t)ib[16] << 8) | (uint32_t)ib[17];
                acv_put_be32(ls + cur + 0u,  0x00080000u | (m36 - 28u));
                acv_put_be32(ls + cur + 4u,  im1._u32[2]);
                acv_put_be32(ls + cur + 8u,  fmt);
                acv_put_be32(ls + cur + 12u, 0x00040000u | (m36 - 4u));
                acv_put_be32(ls + cur + 16u, im0._u32[3]);
                acv_put_be32(ls + cur + 20u, 0x00040000u | m39);
                acv_put_be32(ls + cur + 24u, (depth16 << 20) | im1._u32[1]);
                acv_put_be32(ls + cur + 28u, 0x00040000u | (m36 - 12u));
                acv_put_be32(ls + cur + 32u, im0._u32[2]);
                cur += 36u;
            }

            /* v5: BORDER_COLOR (0x8CD8) */
            const u128 v5 = acv_make_u128(sm0._u32[3], 0u, 0u, 0u);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x50u), v5)) {
                acv_ls_put128(ls, sh + 0x50u, v5);
                acv_put_be32(ls + cur + 0u, 0x00040000u | m36);
                acv_put_be32(ls + cur + 4u, v5._u32[0]);
                cur += 8u;
            }
        }

        if (!r34_nz) {
            acv_put_be32(ls + cur + 0u, 0x00041FD8u);
            acv_put_be32(ls + cur + 4u, 1u);
            cur += 8u;
        }
    }

    if (vert_dirty != 0u) {
        memset(ls + dirty_base + 0x20u, 0, 16u);
        uint32_t im  = state_base + 240u + 0x200u;
        uint32_t sm  = state_base + 10672u + 0x180u;
        uint32_t sh  = dirty_base + 608u + 0x600u;
        uint32_t m25 = 2332u; /* 0x091C */

        for (uint32_t j = 0u; j < 4u; j++, im += 32u, sm += 96u, sh += 96u, m25 += 32u) {
            const u128 im0 = acv_ls_get128(ls, im + 0x00u);
            const u128 im1 = acv_ls_get128(ls, im + 0x10u);
            const u128 sm0 = acv_ls_get128(ls, sm + 0x00u);
            const u128 sm1 = acv_ls_get128(ls, sm + 0x10u);
            const u128 sm2 = acv_ls_get128(ls, sm + 0x20u);

            /* v0: ADDRESS (0x8C40) */
            const u128 v0 = acv_make_u128(
                ((sm0._u32[0] & 0xFFu) << 24) | ((sm0._u32[1] & 0xFFu) << 16) |
                ((sm0._u32[2] & 0xFFu) << 8), 0u, 0u, 0u);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x00u), v0)) {
                acv_ls_put128(ls, sh + 0x00u, v0);
                const uint32_t t0 = acv_shufb1(lut_160F0, (uint8_t)(v0._u32[0] >> 24));
                const uint32_t t1 = acv_shufb1(lut_160F0, (uint8_t)(v0._u32[0] >> 16));
                acv_put_be32(ls + cur + 0u, 0x00040000u | (m25 - 20u));
                acv_put_be32(ls + cur + 4u, t0 | (t1 << 8));
                cur += 8u;
            }

            /* v1: FILTER (0x8B38) */
            const u128 v1 = spu_shli(sm1, 12);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x10u), v1)) {
                acv_ls_put128(ls, sh + 0x10u, v1);
                acv_put_be32(ls + cur + 0u, 0x00040000u | (m25 - 8u));
                acv_put_be32(ls + cur + 4u, spu_cflts(v1, 165)._u32[0] & 0xFFFFu);
                cur += 8u;
            }

            /* v2: CONTROL0 (0x8BA8) */
            const u128 v2 = acv_make_u128(
                (im1._u32[2] != 0u) ? 0xFFFFFFFFu : 0u, sm2._u32[0], sm2._u32[1], sm2._u32[2]);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x20u), v2)) {
                acv_ls_put128(ls, sh + 0x20u, v2);
                const uint32_t w = (((v2._u32[2] << 8) & 0xFFFFu) << 7) |
                                   ((v2._u32[1] << 8) << 19) | (v2._u32[0] << 31);
                acv_put_be32(ls + cur + 0u, 0x00040000u | (m25 - 16u));
                acv_put_be32(ls + cur + 4u, w);
                cur += 8u;
            }

            /* v3/v4: OFFSET + FORMAT + CONTROL3 + IMAGE_RECT (0x8970) */
            if (im1._u32[0] != 0u &&
                (acv_u128_ne(acv_ls_get128(ls, sh + 0x30u), im0) ||
                 acv_u128_ne(acv_ls_get128(ls, sh + 0x40u), im1))) {
                acv_ls_put128(ls, sh + 0x30u, im0);
                acv_ls_put128(ls, sh + 0x40u, im1);
                const uint8_t* const ib = ls + im;
                const uint32_t fmt = ((uint32_t)ib[18] + 1u) |
                                     ((uint32_t)ib[6] << 4) |
                                     ((uint32_t)ib[4] << 8) | ((uint32_t)ib[5] << 16);
                acv_put_be32(ls + cur + 0u,  0x00080000u | (m25 - 28u));
                acv_put_be32(ls + cur + 4u,  im1._u32[2]);
                acv_put_be32(ls + cur + 8u,  fmt);
                acv_put_be32(ls + cur + 12u, 0x00040000u | (m25 - 12u));
                acv_put_be32(ls + cur + 16u, im1._u32[1]);
                acv_put_be32(ls + cur + 20u, 0x00040000u | (m25 - 4u));
                acv_put_be32(ls + cur + 24u, im0._u32[3]);
                cur += 28u;
            }

            /* v5: BORDER_COLOR (0x8D40) */
            const u128 v5 = acv_make_u128(sm0._u32[3], 0u, 0u, 0u);
            if (acv_u128_ne(acv_ls_get128(ls, sh + 0x50u), v5)) {
                acv_ls_put128(ls, sh + 0x50u, v5);
                acv_put_be32(ls + cur + 0u, 0x00040000u | m25);
                acv_put_be32(ls + cur + 4u, v5._u32[0]);
                cur += 8u;
            }
        }

        if (!r34_nz) {
            acv_put_be32(ls + cur + 0u, 0x00041FD8u);
            acv_put_be32(ls + cur + 4u, 2u);
            cur += 8u;
        }
    }

    if (cur != cur0)
        acv_put_be32(ls + gcm_ctx + 8u, cur);
}

int acv_hook_spu1_flush_tex(spu_context* ctx)
{
    const int mode = acv_spu1_flush_tex_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx)
        return 0;
    acv_tex_check* tc = (mode == 2) ? acv_tex_tls() : acv_tex_tls_peek();
    if (__builtin_expect(tc && tc->checking, 0))
        return 0;

    const uint32_t gcm_ctx = ctx->gpr[3]._u32[0];
    const uint32_t wrap    = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u)
        return 0;
    if ((gcm_ctx & 3u) != 0u || gcm_ctx > SPU_LS_SIZE - 16u)
        return 0;

    uint8_t* const ls = ctx->ls;
    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if (((state_base | dirty_base) & 15u) != 0u)
        return 0;
    if (state_base > SPU_LS_SIZE - 12208u || dirty_base > SPU_LS_SIZE - 2528u)
        return 0;

    const uint32_t cur = acv_be32(ls + gcm_ctx + 8u);
    if ((cur & 3u) != 0u || cur > SPU_LS_SIZE - 1344u)
        return 0;
    const uint32_t worst_end = cur + 1344u;

    if (acv_ranges_overlap(state_base + 240u, state_base + 12208u, dirty_base, dirty_base + 2528u) ||
        acv_ranges_overlap(cur, worst_end, gcm_ctx, gcm_ctx + 16u) ||
        acv_ranges_overlap(cur, worst_end, state_base + 240u, state_base + 12208u) ||
        acv_ranges_overlap(cur, worst_end, dirty_base, dirty_base + 2528u) ||
        acv_ranges_overlap(cur, worst_end, 0x160B0u, 0x16110u))
        return 0;

    if (__builtin_expect(mode == 2, 0) && tc && (++tc->count % acv_spu1_flush_tex_every()) == 0u) {
        if (!tc->shadow)
            tc->shadow = (spu_context*)ACV_HOOK_MALLOC(sizeof(spu_context));
        if (tc->shadow) {
            spu_context* ref = tc->shadow;
            memcpy(ref, ctx, sizeof(spu_context));
            ref->ls = ref->ls_store;
            if (ctx->ls != ctx->ls_store)
                memcpy(ref->ls_store, ctx->ls, SPU_LS_SIZE);
            ref->host_depth = 1;
            ref->drain_ret_pc = 0;

            acv_spu1_flush_tex_exec(ls, gcm_ctx, state_base, dirty_base);

            tc->checking = 1;
            spu_0001_at_01A20380_spu_func_00008128(ref);
            tc->checking = 0;

            uint32_t bad = ~0u;
            for (uint32_t a = 0u; a < SPU_LS_SIZE; a += 16u) {
                if (memcmp(ls + a, ref->ls + a, 16u) != 0) { bad = a; break; }
            }
            tc->n++;
            if (bad != ~0u) {
                tc->miss++;
                if (tc->prints < 8u) {
                    tc->prints++;
                    fprintf(stderr,
                            "[acv-spu1-tex] MISMATCH #%llu at LS 0x%05X (cur=0x%X)\n"
                            "  got: %08X %08X %08X %08X\n"
                            "  ref: %08X %08X %08X %08X\n",
                            tc->miss, bad, cur,
                            acv_be32(ls + bad), acv_be32(ls + bad + 4),
                            acv_be32(ls + bad + 8), acv_be32(ls + bad + 12),
                            acv_be32(ref->ls + bad), acv_be32(ref->ls + bad + 4),
                            acv_be32(ref->ls + bad + 8), acv_be32(ref->ls + bad + 12));
                    fflush(stderr);
                }
            } else if ((tc->n & (tc->n - 1)) == 0 && tc->n >= 64) {
                fprintf(stderr, "[acv-spu1-tex] spu=%u check: %llu compared, %llu mismatches\n",
                        ctx->spu_id, tc->n, tc->miss);
                fflush(stderr);
            }
            return 1;
        }
    }

    acv_spu1_flush_tex_exec(ls, gcm_ctx, state_base, dirty_base);
    return 1;
}

/* ============================================================================
 * 8. acv_hook_spu1_flush_fp (0x00006E58) -- FP program & constant diff/patch
 *
 * Diffs fragment program state (state+1184 vs dirty+7040) and optional FP
 * constant table in main RAM (q1.w3) directly against state+5328 without
 * copying unchanged tables through LS[fp_buf] or issuing redundant MFC
 * GET/PUT transfers. Updates only dirty 16-byte constants in main RAM and
 * emits exact GCM inline-transfer + FP control methods into *gcm_ctx.cur.
 * ============================================================================ */
static int acv_spu1_flush_fp_mode(void)
{
    static int m = -1;
    PS3_KNOB(m, ps3_env_int("ACV_SPU_FLUSH_FP", 1));
    return m;
}

static unsigned acv_spu1_flush_fp_every(void)
{
    static int e = -1;
    PS3_KNOB(e, ps3_env_int("ACV_SPU_FLUSH_FP_EVERY", 16));
    return e > 0 ? (unsigned)e : 1u;
}

typedef struct acv_fp_check {
    int checking;
    spu_context* shadow;
    uint8_t* orig_ram;
    uint8_t* got_ram;
    unsigned long long count, n, miss, prints;
} acv_fp_check;
ACV_DEF_TLS(acv_fp_check, t_acv_fp, acv_fp_tls)

static void acv_spu1_flush_fp_exec(spu_context* ctx, uint32_t gcm_ctx,
                                   uint32_t state_base, uint32_t dirty_base,
                                   uint32_t cur0,
                                   int has_consts, uint32_t n_const, uint32_t ea)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t fp_state  = state_base + 1184u;
    const uint32_t fp_consts = state_base + 5328u;
    const uint32_t fp_sh     = dirty_base + 7040u;

    const u128 q0   = acv_ls_get128(ls, fp_state + 0x00u);
    const u128 q1   = acv_ls_get128(ls, fp_state + 0x10u);
    const u128 sh0  = acv_ls_get128(ls, fp_sh + 0x00u);
    const u128 sh1  = acv_ls_get128(ls, fp_sh + 0x10u);
    const u128 q_a0 = acv_ls_get128(ls, state_base + 10320u + 0xA0u);

    /* LS[0x16190] = {0x00000000, 0x00000FC0, 0x00000000, 0x00000000}. */
    u128 q0_eff = q0;
    q0_eff._u32[1] = (q0._u32[1] & ~0x0FC0u) | ((q_a0._u32[1] << 6) & 0x0FC0u);

    const int fp_changed = acv_u128_ne(q0_eff, sh0) || acv_u128_ne(q1, sh1);
    acv_ls_put128(ls, fp_sh + 0x00u, q0_eff);
    acv_ls_put128(ls, fp_sh + 0x10u, q1);

    uint32_t cur = cur0;
    int any_c_dirty = 0;

    if (has_consts) {
        uint8_t* const ram_vals = vm_base + ea;
        const uint8_t* const ram_patch = ram_vals + (n_const << 4);
        const uint32_t fp_off_base = q0_eff._u32[0];
        for (uint32_t k = 0u; k < n_const; k++) {
            const uint32_t idx = acv_be32(ram_patch + k * 8u);
            if (__builtin_expect(idx > 0xFFF0u || fp_consts + (idx << 4) > SPU_LS_SIZE - 16u, 0))
                continue;
            const uint8_t* const csrc = ls + fp_consts + (idx << 4);
            uint8_t* const cdst = ram_vals + (k << 4);
            if (memcmp(cdst, csrc, 16u) != 0) {
                memcpy(cdst, csrc, 16u);
                any_c_dirty = 1;
                const uint32_t off = acv_be32(ram_patch + k * 8u + 4u);
                const uint32_t target = off + fp_off_base;
                const uint32_t aligned = target & ~63u;
                const uint32_t sub_w = (target & 63u) >> 2;
                const uint32_t c0 = acv_be32(csrc + 0u);
                const uint32_t c1 = acv_be32(csrc + 4u);
                const uint32_t c2 = acv_be32(csrc + 8u);
                const uint32_t c3 = acv_be32(csrc + 12u);
                uint8_t* const o = ls + cur;
                acv_put_be32(o +  0u, 0x00046188u);
                acv_put_be32(o +  4u, 0xFEED0000u);
                acv_put_be32(o +  8u, 0x0004630Cu);
                acv_put_be32(o + 12u, aligned);
                acv_put_be32(o + 16u, 0x00086300u);
                acv_put_be32(o + 20u, 11u);
                acv_put_be32(o + 24u, 0x10001000u);
                acv_put_be32(o + 28u, 0x000CA304u);
                acv_put_be32(o + 32u, sub_w);
                acv_put_be32(o + 36u, 0x00010004u);
                acv_put_be32(o + 40u, 0x00010004u);
                acv_put_be32(o + 44u, 0x0010A400u);
                acv_put_be32(o + 48u, (c0 << 16) | (c0 >> 16));
                acv_put_be32(o + 52u, (c1 << 16) | (c1 >> 16));
                acv_put_be32(o + 56u, (c2 << 16) | (c2 >> 16));
                acv_put_be32(o + 60u, (c3 << 16) | (c3 >> 16));
                cur += 64u;
            }
        }
    }

    if (fp_changed) {
        const uint8_t* const p = ls + fp_sh;
        acv_put_be32(ls + cur + 0u,  0x000408E4u);
        acv_put_be32(ls + cur + 4u,  (q0_eff._u32[0] & 0x1FFFFFFFu) | 1u);
        acv_put_be32(ls + cur + 8u,  0x00041FF4u);
        acv_put_be32(ls + cur + 12u, q0_eff._u32[1]);
        cur += 16u;

        uint32_t m_en = ((uint32_t)p[8]  << 8) | (uint32_t)p[9];
        uint32_t m_b0 = ((uint32_t)p[10] << 8) | (uint32_t)p[11];
        uint32_t m_b4 = ((uint32_t)p[12] << 8) | (uint32_t)p[13];
        uint32_t reg  = 0x0B40u;
        while (m_en != 0u) {
            if (m_en & 1u) {
                acv_put_be32(ls + cur + 0u, 0x00040000u | reg);
                acv_put_be32(ls + cur + 4u, ((m_b4 & 1u) << 4) | (m_b0 & 1u));
                cur += 8u;
            }
            m_en >>= 1;
            m_b0 >>= 1;
            m_b4 >>= 1;
            reg += 4u;
        }

        const uint32_t r36 = (p[20] > 1u) ? ((uint32_t)p[20] << 24) : 0x02000000u;
        const uint32_t w1d60 = r36 | ((uint32_t)p[16] << 24) | ((uint32_t)p[17] << 16) |
                               ((uint32_t)p[18] << 8) | (uint32_t)p[19];
        acv_put_be32(ls + cur + 0u, 0x00041D60u);
        acv_put_be32(ls + cur + 4u, w1d60);
        cur += 8u;
    } else if (any_c_dirty) {
        acv_put_be32(ls + cur + 0u, 0x000408E4u);
        acv_put_be32(ls + cur + 4u, q0_eff._u32[0] | 1u);
        cur += 8u;
    }

    if (cur != cur0)
        acv_put_be32(ls + gcm_ctx + 8u, cur);
}

int acv_hook_spu1_flush_fp(spu_context* ctx)
{
    const int mode = acv_spu1_flush_fp_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx)
        return 0;
    acv_fp_check* fc = (mode == 2) ? acv_fp_tls() : acv_fp_tls_peek();
    if (__builtin_expect(fc && fc->checking, 0))
        return 0;

    const uint32_t gcm_ctx = ctx->gpr[3]._u32[0];
    const uint32_t wrap    = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u)
        return 0;
    if ((gcm_ctx & 3u) != 0u || gcm_ctx > SPU_LS_SIZE - 16u)
        return 0;

    uint8_t* const ls = ctx->ls;
    const uint32_t fp_buf     = acv_be32(ls + wrap + 0x20u);
    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if (((state_base | dirty_base) & 15u) != 0u)
        return 0;
    if (state_base > SPU_LS_SIZE - 10496u || dirty_base > SPU_LS_SIZE - 7072u)
        return 0;

    const uint32_t fp_state  = state_base + 1184u;
    const uint32_t fp_consts = state_base + 5328u;
    const uint32_t fp_sh     = dirty_base + 7040u;

    const int32_t n_bytes_s = (int32_t)acv_be32(ls + fp_state + 0x24u);
    const int has_consts = (n_bytes_s > 0);
    uint32_t n_bytes = 0u;
    uint32_t n_const = 0u;
    uint32_t ea = 0u;
    uint32_t max_c_end = fp_consts;

    if (has_consts) {
        if (!vm_base || ctx->mfc_eah != 0u || ctx->policy_mode || (ctx->event_mask & 1u) ||
            g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag)
            return 0;
        n_bytes = (uint32_t)n_bytes_s;
        n_const = acv_be32(ls + fp_state + 0x18u);
        ea      = acv_be32(ls + fp_state + 0x1Cu);
        if (n_bytes > 16384u || (n_bytes & 15u) != 0u)
            return 0;
        if (n_const == 0u || n_const > 512u || n_const * 24u > n_bytes)
            return 0;
        if (ea < 0x10000u || (ea & 15u) != 0u || ea >= 0xD0000000u || n_bytes > 0xD0000000u - ea)
            return 0;
        if ((fp_buf & 15u) != 0u || fp_buf > SPU_LS_SIZE - n_bytes)
            return 0;
        for (uint32_t a = ea & ~127u, end = ea + (n_const << 4); a < end; a += 128u) {
            if (__builtin_expect(spu_coh_is_reserved(a), 0))
                return 0;
        }
        const uint8_t* const patch = vm_base + ea + (n_const << 4);
        uint32_t max_idx = 0u;
        for (uint32_t k = 0u; k < n_const; k++) {
            const uint32_t idx = acv_be32(patch + k * 8u);
            if (idx > 0xFFF0u || fp_consts + (idx << 4) > SPU_LS_SIZE - 16u)
                return 0;
            if (idx > max_idx) max_idx = idx;
        }
        max_c_end = fp_consts + ((max_idx + 1u) << 4);
    }

    const uint32_t cur = acv_be32(ls + gcm_ctx + 8u);
    const uint32_t worst_bytes = (has_consts ? (n_const * 64u) : 0u) + 152u;
    if ((cur & 3u) != 0u || cur > SPU_LS_SIZE || worst_bytes > SPU_LS_SIZE - cur)
        return 0;
    const uint32_t worst_end = cur + worst_bytes;

    if (acv_ranges_overlap(fp_state, fp_state + 48u, fp_sh, fp_sh + 32u) ||
        acv_ranges_overlap(gcm_ctx, gcm_ctx + 16u, fp_sh, fp_sh + 32u) ||
        acv_ranges_overlap(state_base + 10480u, state_base + 10496u, fp_sh, fp_sh + 32u) ||
        acv_ranges_overlap(cur, worst_end, gcm_ctx, gcm_ctx + 16u) ||
        acv_ranges_overlap(cur, worst_end, fp_state, fp_state + 48u) ||
        acv_ranges_overlap(cur, worst_end, state_base + 10480u, state_base + 10496u) ||
        acv_ranges_overlap(cur, worst_end, fp_sh, fp_sh + 32u))
        return 0;
    if (has_consts &&
        (acv_ranges_overlap(cur, worst_end, fp_consts, max_c_end) ||
         acv_ranges_overlap(fp_sh, fp_sh + 32u, fp_consts, max_c_end)))
        return 0;

    if (__builtin_expect(mode == 2, 0) && fc && (++fc->count % acv_spu1_flush_fp_every()) == 0u) {
        if (!fc->shadow)   fc->shadow   = (spu_context*)ACV_HOOK_MALLOC(sizeof(spu_context));
        if (!fc->orig_ram) fc->orig_ram = (uint8_t*)ACV_HOOK_MALLOC(8192u);
        if (!fc->got_ram)  fc->got_ram  = (uint8_t*)ACV_HOOK_MALLOC(8192u);
        if (fc->shadow && fc->orig_ram && fc->got_ram) {
            spu_context* ref = fc->shadow;
            memcpy(ref, ctx, sizeof(spu_context));
            ref->ls = ref->ls_store;
            if (ctx->ls != ctx->ls_store)
                memcpy(ref->ls_store, ctx->ls, SPU_LS_SIZE);
            ref->host_depth = 1;
            ref->drain_ret_pc = 0;

            const uint32_t ram_sz = has_consts ? (n_const << 4) : 0u;
            if (ram_sz)
                memcpy(fc->orig_ram, vm_base + ea, ram_sz);

            acv_spu1_flush_fp_exec(ctx, gcm_ctx, state_base, dirty_base, cur, has_consts, n_const, ea);

            if (ram_sz) {
                memcpy(fc->got_ram, vm_base + ea, ram_sz);
                memcpy(vm_base + ea, fc->orig_ram, ram_sz);
            }

            fc->checking = 1;
            spu_0001_at_01A20380_spu_func_00006E58(ref);
            fc->checking = 0;

            const uint32_t sp = ctx->gpr[1]._u32[0];
            const uint32_t slo = (sp >= 0x30u) ? (sp - 0x30u) : 0u;
            const uint32_t shi = sp;
            uint32_t bad = ~0u;
            for (uint32_t a = 0u; a < SPU_LS_SIZE; a += 16u) {
                if (a + 16u > slo && a < shi) continue;
                if (has_consts && a + 16u > fp_buf && a < fp_buf + n_bytes) continue;
                if (memcmp(ls + a, ref->ls + a, 16u) != 0) { bad = a; break; }
            }
            const int ram_bad = (ram_sz && memcmp(fc->got_ram, vm_base + ea, ram_sz) != 0);
            fc->n++;
            if (bad != ~0u || ram_bad) {
                fc->miss++;
                if (fc->prints < 8u) {
                    fc->prints++;
                    if (bad != ~0u) {
                        fprintf(stderr,
                                "[acv-spu1-fp] MISMATCH #%llu at LS 0x%05X (cur=0x%X hc=%d nc=%u)\n"
                                "  got: %08X %08X %08X %08X\n"
                                "  ref: %08X %08X %08X %08X\n",
                                fc->miss, bad, cur, has_consts, n_const,
                                acv_be32(ls + bad), acv_be32(ls + bad + 4),
                                acv_be32(ls + bad + 8), acv_be32(ls + bad + 12),
                                acv_be32(ref->ls + bad), acv_be32(ref->ls + bad + 4),
                                acv_be32(ref->ls + bad + 8), acv_be32(ref->ls + bad + 12));
                    } else {
                        fprintf(stderr,
                                "[acv-spu1-fp] RAM MISMATCH #%llu at EA 0x%08X (nc=%u sz=%u)\n",
                                fc->miss, ea, n_const, ram_sz);
                    }
                    fflush(stderr);
                }
            } else if ((fc->n & (fc->n - 1)) == 0 && fc->n >= 64) {
                fprintf(stderr, "[acv-spu1-fp] spu=%u check: %llu compared, %llu mismatches\n",
                        ctx->spu_id, fc->n, fc->miss);
                fflush(stderr);
            }
            return 1;
        }
    }

    acv_spu1_flush_fp_exec(ctx, gcm_ctx, state_base, dirty_base, cur, has_consts, n_const, ea);
    return 1;
}

/* ============================================================================
 * 9. Unchanged-state fast paths for 0x6178, 0x7638, 0x7928, 0x8DA8
 *
 * Each render-state sub-flusher in 0x60C0 checks `if (dirty[0] == 0) return;`
 * rather than testing its own dirty bit, so every draw call with ANY dirty
 * render-state bit runs all five sub-flushers even when 95%+ of their own
 * shadowed state is unchanged. Checking shadow equality natively and clearing
 * only that sub-flusher's dirty bit avoids ~300 lifted SPU instructions per
 * draw; whenever any shadowed value actually changed, we return 0 atomically
 * so lifted code emits the exact GCM methods.
 * Knob: ACV_SPU_FLUSH_MISC=0|1|2 (default 1; 2 self-checks vs lifted).
 * ============================================================================ */
static int acv_spu1_flush_misc_mode(void)
{
    static int m = -1;
    PS3_KNOB(m, ps3_env_int("ACV_SPU_FLUSH_MISC", 1));
    return m;
}

static unsigned acv_spu1_flush_misc_every(void)
{
    static int e = -1;
    PS3_KNOB(e, ps3_env_int("ACV_SPU_FLUSH_MISC_EVERY", 32));
    return e > 0 ? (unsigned)e : 1u;
}

typedef struct acv_misc_check {
    int checking;
    spu_context* shadow;
    unsigned long long count, n, miss, prints;
} acv_misc_check;
ACV_DEF_TLS(acv_misc_check, t_acv_misc, acv_misc_tls)

static inline void acv_clear_dirty0_bit(uint8_t* dp0, uint8_t bit)
{
    const uint8_t mask = (uint8_t)~bit;
    dp0[3]  &= mask;
    dp0[7]  &= mask;
    dp0[11] &= mask;
    dp0[15] &= mask;
}

static int acv_misc_verify(spu_context* ctx, const char* tag, uint32_t stack_bytes,
                           void (*lifted_fn)(spu_context*), uint8_t* dp0, uint8_t clr_bit, int do_clr)
{
    acv_misc_check* mc = acv_misc_tls();
    if (!mc || (++mc->count % acv_spu1_flush_misc_every()) != 0u) {
        if (do_clr) acv_clear_dirty0_bit(dp0, clr_bit);
        return 1;
    }
    if (!mc->shadow) mc->shadow = (spu_context*)ACV_HOOK_MALLOC(sizeof(spu_context));
    if (!mc->shadow) {
        if (do_clr) acv_clear_dirty0_bit(dp0, clr_bit);
        return 1;
    }
    spu_context* ref = mc->shadow;
    memcpy(ref, ctx, sizeof(spu_context));
    ref->ls = ref->ls_store;
    if (ctx->ls != ctx->ls_store)
        memcpy(ref->ls_store, ctx->ls, SPU_LS_SIZE);
    ref->host_depth = 1;
    ref->drain_ret_pc = 0;

    if (do_clr) acv_clear_dirty0_bit(dp0, clr_bit);

    mc->checking = 1;
    lifted_fn(ref);
    mc->checking = 0;

    const uint32_t sp = ctx->gpr[1]._u32[0];
    const uint32_t slo = (stack_bytes && sp >= stack_bytes) ? (sp - stack_bytes) : 0u;
    const uint32_t shi = stack_bytes ? sp : 0u;
    uint32_t bad = ~0u;
    for (uint32_t a = 0u; a < SPU_LS_SIZE; a += 16u) {
        if (stack_bytes && a + 16u > slo && a < shi) continue;
        if (memcmp(ctx->ls + a, ref->ls + a, 16u) != 0) { bad = a; break; }
    }
    mc->n++;
    if (bad != ~0u) {
        mc->miss++;
        if (mc->prints < 8u) {
            mc->prints++;
            fprintf(stderr,
                    "[acv-spu1-%s] MISMATCH #%llu at LS 0x%05X\n"
                    "  got: %08X %08X %08X %08X\n"
                    "  ref: %08X %08X %08X %08X\n",
                    tag, mc->miss, bad,
                    acv_be32(ctx->ls + bad), acv_be32(ctx->ls + bad + 4),
                    acv_be32(ctx->ls + bad + 8), acv_be32(ctx->ls + bad + 12),
                    acv_be32(ref->ls + bad), acv_be32(ref->ls + bad + 4),
                    acv_be32(ref->ls + bad + 8), acv_be32(ref->ls + bad + 12));
            fflush(stderr);
        }
    } else if ((mc->n & (mc->n - 1)) == 0 && mc->n >= 64) {
        fprintf(stderr, "[acv-spu1-misc] spu=%u check: %llu compared, %llu mismatches\n",
                ctx->spu_id, mc->n, mc->miss);
        fflush(stderr);
    }
    return 1;
}

/* 0x6178: render-state group 0 (dirty bit 0 = &1, shadow dirty+112) */
int acv_hook_spu1_flush_rs0(spu_context* ctx)
{
    const int mode = acv_spu1_flush_misc_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx) return 0;
    acv_misc_check* mc = (mode == 2) ? acv_misc_tls() : acv_misc_tls_peek();
    if (__builtin_expect(mc && mc->checking, 0)) return 0;

    const uint32_t wrap = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u) return 0;
    uint8_t* const ls = ctx->ls;
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if ((dirty_base & 15u) != 0u || dirty_base > SPU_LS_SIZE - 208u) return 0;
    uint8_t* const dp0 = ls + dirty_base;
    if (acv_be32(dp0) == 0u) {
        return (__builtin_expect(mode == 2, 0))
            ? acv_misc_verify(ctx, "rs0", 0u, spu_0001_at_01A20380_spu_func_00006178, dp0, 1u, 0) : 1;
    }

    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    if ((state_base & 15u) != 0u || state_base > SPU_LS_SIZE - 10464u) return 0;
    const uint32_t sb = state_base + 10320u;
    const uint32_t sh = dirty_base + 112u;

    const u128 q0  = acv_ls_get128(ls, sb + 0x00u);
    const u128 q10 = acv_ls_get128(ls, sb + 0x10u);
    const u128 q60 = acv_ls_get128(ls, sb + 0x60u);
    const u128 q70 = acv_ls_get128(ls, sb + 0x70u);
    const u128 q80 = acv_ls_get128(ls, sb + 0x80u);

    const u128 v0 = acv_make_u128(q0._u32[3], 0u, 0u, 0u);
    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x00u), v0)) return 0;
    if (q0._u32[3] != 0u) {
        const u128 v1 = acv_make_u128(q10._u32[0], q10._u32[1], 0u, 0u);
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0x10u), v1)) return 0;
    }
    const u128 v2 = acv_make_u128(q60._u32[1], 0u, 0u, 0u);
    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x20u), v2)) return 0;
    if (q60._u32[1] != 0u) {
        const u128 v3 = (q60._u32[2] == 0u)
            ? acv_make_u128(q70._u32[1], q70._u32[2], q70._u32[1], q70._u32[2])
            : acv_make_u128(q70._u32[1], q70._u32[2], q70._u32[3], q80._u32[0]);
        const u128 v4 = acv_make_u128(q70._u32[0], 0u, 0u, 0u);
        const u128 v5 = acv_make_u128(((q60._u32[3] & 0xFFFFu) << 16) | (q80._u32[1] & 0xFFFFu), 0u, 0u, 0u);
        if (acv_u128_ne(acv_ls_get128(ls, sh + 0x30u), v3) ||
            acv_u128_ne(acv_ls_get128(ls, sh + 0x40u), v4) ||
            acv_u128_ne(acv_ls_get128(ls, sh + 0x50u), v5))
            return 0;
    }
    if (__builtin_expect(mode == 2, 0))
        return acv_misc_verify(ctx, "rs0", 0u, spu_0001_at_01A20380_spu_func_00006178, dp0, 1u, 1);
    acv_clear_dirty0_bit(dp0, 1u);
    return 1;
}

/* 0x7638: render-state group 3 (dirty bit 3 = &8, shadow dirty+544) */
int acv_hook_spu1_flush_rs3(spu_context* ctx)
{
    const int mode = acv_spu1_flush_misc_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx) return 0;
    acv_misc_check* mc = (mode == 2) ? acv_misc_tls() : acv_misc_tls_peek();
    if (__builtin_expect(mc && mc->checking, 0)) return 0;

    const uint32_t wrap = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u) return 0;
    uint8_t* const ls = ctx->ls;
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if ((dirty_base & 15u) != 0u || dirty_base > SPU_LS_SIZE - 608u) return 0;
    uint8_t* const dp0 = ls + dirty_base;
    if (acv_be32(dp0) == 0u) {
        return (__builtin_expect(mode == 2, 0))
            ? acv_misc_verify(ctx, "rs3", 0u, spu_0001_at_01A20380_spu_func_00007638, dp0, 8u, 0) : 1;
    }

    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    if ((state_base & 15u) != 0u || state_base > SPU_LS_SIZE - 10672u) return 0;
    const uint32_t sb = state_base + 10320u;
    const uint32_t sh = dirty_base + 544u;

    const u128 q0   = acv_ls_get128(ls, sb + 0x00u);
    const u128 qA0  = acv_ls_get128(ls, sb + 0xA0u);
    const u128 q140 = acv_ls_get128(ls, sb + 0x140u);
    const u128 q150 = acv_ls_get128(ls, sb + 0x150u);

    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x00u), acv_make_u128(q0._u32[2], 0u, 0u, 0u)) ||
        acv_u128_ne(acv_ls_get128(ls, sh + 0x10u), acv_make_u128(qA0._u32[2], 0u, 0u, 0u)) ||
        acv_u128_ne(acv_ls_get128(ls, sh + 0x20u), acv_make_u128(q150._u32[3], 0u, 0u, 0u)))
        return 0;
    if (q150._u32[3] != 0u &&
        acv_u128_ne(acv_ls_get128(ls, sh + 0x30u), acv_make_u128(q140._u32[3], q150._u32[2], 0u, 0u)))
        return 0;

    if (__builtin_expect(mode == 2, 0))
        return acv_misc_verify(ctx, "rs3", 0u, spu_0001_at_01A20380_spu_func_00007638, dp0, 8u, 1);
    acv_clear_dirty0_bit(dp0, 8u);
    return 1;
}

/* 0x7928: render-state group 2 (dirty bit 2 = &4, shadow dirty+384) */
int acv_hook_spu1_flush_rs2(spu_context* ctx)
{
    const int mode = acv_spu1_flush_misc_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx) return 0;
    acv_misc_check* mc = (mode == 2) ? acv_misc_tls() : acv_misc_tls_peek();
    if (__builtin_expect(mc && mc->checking, 0)) return 0;

    const uint32_t wrap = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u) return 0;
    uint8_t* const ls = ctx->ls;
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if ((dirty_base & 15u) != 0u || dirty_base > SPU_LS_SIZE - 544u) return 0;
    uint8_t* const dp0 = ls + dirty_base;
    if (acv_be32(dp0) == 0u) {
        return (__builtin_expect(mode == 2, 0))
            ? acv_misc_verify(ctx, "rs2", 0u, spu_0001_at_01A20380_spu_func_00007928, dp0, 4u, 0) : 1;
    }

    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    if ((state_base & 15u) != 0u || state_base > SPU_LS_SIZE - 10672u) return 0;
    const uint32_t sb = state_base + 10320u;
    const uint32_t sh = dirty_base + 384u;

    const u128 q0   = acv_ls_get128(ls, sb + 0x00u);
    const u128 qA0  = acv_ls_get128(ls, sb + 0xA0u);
    const u128 qC0  = acv_ls_get128(ls, sb + 0xC0u);
    const u128 qD0  = acv_ls_get128(ls, sb + 0xD0u);
    const u128 qE0  = acv_ls_get128(ls, sb + 0xE0u);
    const u128 q110 = acv_ls_get128(ls, sb + 0x110u);
    const u128 q150 = acv_ls_get128(ls, sb + 0x150u);

    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x00u), acv_make_u128(q0._u32[0] != 0u ? 1u : 0u, 0u, 0u, 0u))) return 0;
    if (q0._u32[0] != 0u &&
        acv_u128_ne(acv_ls_get128(ls, sh + 0x10u), acv_make_u128(q0._u32[0], 0u, 0u, 0u))) return 0;
    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x20u), acv_make_u128(q0._u32[1], 0u, 0u, 0u)) ||
        acv_u128_ne(acv_ls_get128(ls, sh + 0x30u), acv_make_u128(qA0._u32[1], 0u, 0u, 0u)) ||
        acv_u128_ne(acv_ls_get128(ls, sh + 0x40u), acv_make_u128(qD0._u32[0], 0u, 0u, 0u)))
        return 0;
    if (qD0._u32[0] != 0u &&
        acv_u128_ne(acv_ls_get128(ls, sh + 0x50u), acv_make_u128(qD0._u32[1], 0u, 0u, 0u))) return 0;
    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x60u), acv_make_u128(q110._u32[3], qC0._u32[2], 0u, 0u)) ||
        acv_u128_ne(acv_ls_get128(ls, sh + 0x70u), acv_make_u128(qE0._u32[1], 0u, 0u, 0u)) ||
        acv_u128_ne(acv_ls_get128(ls, sh + 0x80u), acv_make_u128(qE0._u32[0], qD0._u32[3], 0u, 0u)) ||
        acv_u128_ne(acv_ls_get128(ls, sh + 0x90u), acv_make_u128(q150._u32[2], 0u, 0u, 0u)))
        return 0;

    if (__builtin_expect(mode == 2, 0))
        return acv_misc_verify(ctx, "rs2", 0u, spu_0001_at_01A20380_spu_func_00007928, dp0, 4u, 1);
    acv_clear_dirty0_bit(dp0, 4u);
    return 1;
}

/* 0x8DA8: render-target / viewport / scissor / zcull flush (dirty bit 4 = &16, shadow dirty+2528) */
int acv_hook_spu1_flush_vp_rt(spu_context* ctx)
{
    const int mode = acv_spu1_flush_misc_mode();
    if (!mode || g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx) return 0;
    acv_misc_check* mc = (mode == 2) ? acv_misc_tls() : acv_misc_tls_peek();
    if (__builtin_expect(mc && mc->checking, 0)) return 0;

    const uint32_t wrap = ctx->gpr[4]._u32[0];
    if ((wrap & 15u) != 0u || wrap > SPU_LS_SIZE - 0x60u) return 0;
    uint8_t* const ls = ctx->ls;
    const uint32_t dirty_base = acv_be32(ls + wrap + 0x50u);
    if ((dirty_base & 15u) != 0u || dirty_base > SPU_LS_SIZE - 2912u) return 0;
    uint8_t* const dp0 = ls + dirty_base;
    if (acv_be32(dp0) == 0u) {
        return (__builtin_expect(mode == 2, 0))
            ? acv_misc_verify(ctx, "vprt", 0xB0u, spu_0001_at_01A20380_spu_func_00008DA8, dp0, 16u, 0) : 1;
    }

    const uint32_t state_base = acv_be32(ls + wrap + 0x40u);
    if ((state_base & 15u) != 0u || state_base > SPU_LS_SIZE - 10608u) return 0;
    const uint32_t sb = state_base + 10320u;
    const uint32_t sh = dirty_base + 2528u;

    /* Fast-check render targets (5x 16B) and viewport (1x 16B) first. */
    if (memcmp(ls + state_base, ls + sh + 0x100u, 96u) != 0)
        return 0;

    const u128 q110 = acv_ls_get128(ls, sb + 0x110u);
    const uint32_t half_w = (q110._u32[2] == 0u) ? 0x3F000000u : 0u;
    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x170u), acv_make_u128(half_w, half_w, 0u, 0u)))
        return 0;

    const u128 qD0 = acv_ls_get128(ls, sb + 0xD0u);
    const u128 v_lim = acv_make_u128(0x00000FFFu, 0x00000FFFu, 0x00001000u, 0x00001000u);
    u128 v34;
    if (qD0._u32[2] == 0u) {
        v34 = acv_make_u128(0u, 0u, 0x00001000u, 0x00001000u);
    } else {
        const u128 s60 = acv_ls_get128(ls, state_base + 0x60u);
        const u128 r59 = spu_andc(s60, spu_cgth(spu_zero(), s60));
        v34 = spu_selb(r59, v_lim, spu_cgth(r59, v_lim));
    }
    if (acv_u128_ne(acv_ls_get128(ls, sh + 0x160u), v34))
        return 0;

    const u128 s4 = acv_ls_get128(ls, state_base + 0x40u);
    if (s4._u32[2] != 0u) {
        const uint32_t slot_sh = sh + ((s4._u32[0] & 7u) << 4);
        const u128 d80_0 = acv_ls_get128(ls, dirty_base + 80u);
        const u128 d80_1 = acv_ls_get128(ls, dirty_base + 96u);
        const u128 r28 = spu_andi(spu_or(spu_ceqi(d80_0, 6), spu_ceqi(d80_0, 4)), 1);
        const u128 r78 = spu_ceqi(r28, 0);
        const u128 r77 = spu_ceqbi(s4, 2);
        const u128 r27 = spu_shufb(spu_andi(spu_or(r77, r78), 1), r28, acv_ls_get128(ls, 0x16210u));
        if (acv_u128_ne(acv_ls_get128(ls, slot_sh + 0x00u), r27) ||
            acv_u128_ne(acv_ls_get128(ls, slot_sh + 0x80u), d80_1))
            return 0;
    }

    if (__builtin_expect(mode == 2, 0))
        return acv_misc_verify(ctx, "vprt", 0xB0u, spu_0001_at_01A20380_spu_func_00008DA8, dp0, 16u, 1);
    acv_clear_dirty0_bit(dp0, 16u);
    return 1;
}

/* ============================================================================
 * FMOD Ex PS3 SPU mixer hooks (spu_0003_at_01AA1200.elf, image 4)
 *
 * Wired via spu_lifter.py --regions:
 *   --native-block 0xF97C-0xF994=acv_hook_fmod_throttle
 *   --native-block 0x5160-0x51E8=acv_hook_fmod_mix8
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

/* 0xF97C..0xF994: PS3 EIB memory-bus throttle busy-wait loop.
 * On PS3, FMOD accumulates elapsed mix ms in LS[0x145B0] via SPU_RdDec and,
 * when > 1.0 ms, spins 17,500 iterations of `rdch $r2, SPU_RdDec` (~30 us on
 * Cell SPU) before zeroing LS[0x145B0]. On host CPUs each SPU_RdDec calls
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
    spu_ls_write128(ctx, 0x145B0u, ctx->gpr[50]);
    return 1;
}

/* 0x5160..0x51E8: FMOD 8-channel output float mix-matrix accumulate:
 *   for s in 0..r86-1:
 *     for j in 0..7:
 *       out[s*8 + j] += sum_{k=0..7} in[s*in_stride + k] * mat[j*16 + k]
 * Jumps directly to 0x51E8 (`br 0x5298`, function epilogue). */
int acv_hook_fmod_mix8(spu_context* ctx)
{
    if (!acv_fmod_mix8_enabled() ||
        g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx)
        return 0;

    if (ctx->gpr[11]._u32[0] != 0u || ctx->gpr[17]._u32[0] != 0u)
        return 0;

    const uint32_t out_base = ctx->gpr[10]._u32[0];
    if (ctx->gpr[82]._u32[0] != out_base)
        return 0;

    const uint32_t num_samples = ctx->gpr[86]._u32[0];
    if (num_samples == 0u || num_samples > 4096u)
        return 0;

    const uint32_t in_base   = ctx->gpr[84]._u32[0];
    const uint32_t in_stride = ctx->gpr[7]._u32[0];
    const uint32_t mat_base  = ctx->gpr[1]._u32[0] + 64u;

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

    /* Update loop-carried registers to match exit at 0x51E8 (`br 0x5298`). */
    ctx->gpr[10] = spu_splat_u32(op);
    ctx->gpr[82] = spu_splat_u32(op);
    ctx->gpr[11] = spu_zero();
    ctx->gpr[17] = spu_splat_u32(num_samples);
    ctx->gpr[84] = spu_splat_u32(ip);
    return 1;
}

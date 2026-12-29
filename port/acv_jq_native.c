/* acv_jq_native.c: run Armored Core V's Edge geometry JobQueue jobs on host threads.
 *
 * Off unless ACV_JQ_NATIVE=<threads> is set (port/acv_config.cpp enables it by default
 * based on hardware thread count on Linux, Steam Deck, and Windows).
 *
 * In a busy scene the HighGraphics ring consumer (SPU_0001) pushes ~90,000 geometry jobs a
 * second through cellSpursJobQueuePort2PushJob2, about 32 at a time, and then waits for them
 * in Port2TrySync. Each job is the same binary (0xAC20 bytes at guest 0x01A25580). Run the
 * usual way, a job costs a SPURS worker ~36 us, of which only about half is the job: the
 * rest is Sony's JobQueue policy module (lifted firmware code that re-runs its start-up on
 * every one of ~44,000 entries a second) and the emulated lock-line traffic of the queue.
 *
 * Here the push is taken before it reaches the queue. The 256-byte descriptor is copied,
 * and a host thread stages the job the way the policy module does (measured at its job
 * call, JQ_JOBDUMP probe, 2026-12-10) and runs the lifted job entry directly:
 *
 *     LS 0x068D0  CellSpursJobContext2       r3
 *     LS 0x07C00  job binary (image 103)     entry
 *     LS 0x12880  ioBuffer                   input DMA list lands here
 *     LS io+size  scratch, then 8 KB stack   r1 = top - 0x60
 *     LS 0x3F000  CellSpursJob256            r4
 *     LS 0x3FF00  SPU_JOB_RETURN_LS          r0; the runtime halts the run there
 *
 * The job does its own output DMA and its own atomics on the shared output buffer, exactly
 * as it does under the policy module, so nothing else changes for the game. Port2TrySync
 * (acv_hook_jq_trysync) reports EAGAIN while native jobs are outstanding.
 *
 * Not handled yet: any job other than that one binary (declined, takes the normal path),
 * eaJobDescriptor in the context (0: the queue's own copy does not exist).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"
#ifdef _WIN32
#include "ps3emu/ps3_pcore.h"
#endif

#ifndef VM_HLE_INJECT_BASE
#define VM_HLE_INJECT_BASE 0x20000000u
#endif

extern uint8_t* vm_base;
extern int spu_run_with_halt(void (*)(spu_context*), spu_context*);
typedef void (*jqn_fn)(spu_context*);
extern jqn_fn spu_lookup(uint32_t addr, int image_id);

#define JQN_BIN_EA      0x01A25580u
#define JQN_BIN_SIZE    0xAC20u
#define JQN_BIN_LS      0x07C00u
#define JQN_CTX_LS      0x068D0u
#define JQN_IO_LS       0x12880u
#define JQN_ACVD_BIN_EA   0x01B8CC00u
#define JQN_ACVD_BIN_SIZE 0xACA0u
#define JQN_ACVD_IO_LS    0x12900u
#define JQN_DESC_LS     0x3F000u
#define JQN_RETURN_LS   0x3FF00u
#define JQN_LIMIT_LS    0x3EF00u      /* stack top may not pass this */
#define JQN_DESC_SIZE   256u
#define JQN_RING        4096u         /* descriptors queued at once (power of two) */
#define JQN_MAX_THREADS 12

/* Active title binary constants (defaults to Armored Core V BLUS30516 v01.03;
 * switched to Armored Core: Verdict Day BLUS31194 v01.02 when OVERED_TITLE=acvd). */
static uint32_t s_bin_ea   = JQN_BIN_EA;
static uint32_t s_bin_size = JQN_BIN_SIZE;
static uint32_t s_io_ls    = JQN_IO_LS;
static int      s_is_acvd  = 0;

static int jqn_str_has_ci(const char* hay, const char* needle)
{
    if (!hay || !needle || !*needle) return 0;
    for (const char* p = hay; *p; p++) {
        const char* a = p;
        const char* b = needle;
        while (*a && *b) {
            unsigned char ca = (unsigned char)*a;
            unsigned char cb = (unsigned char)*b;
            if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
            if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
            if (ca != cb) break;
            a++; b++;
        }
        if (!*b) return 1;
    }
    return 0;
}

static void jqn_select_title_params(void)
{
    const char* t = getenv("OVERED_TITLE");
    if (!t || !*t) t = getenv("PS3_TITLE");
    const int is_acvd = t && (
        jqn_str_has_ci(t, "acvd") ||
        jqn_str_has_ci(t, "blus31194") ||
        jqn_str_has_ci(t, "verdict day") ||
        ((t[0] == 'v' || t[0] == 'V') && (t[1] == 'd' || t[1] == 'D') && t[2] == '\0')
    );
    s_is_acvd = is_acvd ? 1 : 0;
    if (is_acvd) {
        s_bin_ea   = JQN_ACVD_BIN_EA;
        s_bin_size = JQN_ACVD_BIN_SIZE;
        s_io_ls    = JQN_ACVD_IO_LS;
    } else {
        s_bin_ea   = JQN_BIN_EA;
        s_bin_size = JQN_BIN_SIZE;
        s_io_ls    = JQN_IO_LS;
    }
}

static inline uint32_t jqn_be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint16_t jqn_be16(const uint8_t* p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static inline void jqn_put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* ===========================================================================
 * OS & atomic primitives (POSIX pthreads / Win32 SRWLOCK + CONDITION_VARIABLE)
 * ===========================================================================*/
#ifdef _WIN32
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <malloc.h>

#define JQN_PAUSE() YieldProcessor()
static inline void jqn_yield(void) { SwitchToThread(); }

typedef SRWLOCK            jqn_mutex_t;
typedef CONDITION_VARIABLE jqn_cond_t;
typedef uint64_t           jqn_deadline_t;
#define JQN_MUTEX_INIT SRWLOCK_INIT
#define JQN_COND_INIT  CONDITION_VARIABLE_INIT

static inline void jqn_mutex_lock(jqn_mutex_t* m)   { AcquireSRWLockExclusive(m); }
static inline void jqn_mutex_unlock(jqn_mutex_t* m) { ReleaseSRWLockExclusive(m); }
static inline void jqn_cond_wait(jqn_cond_t* cv, jqn_mutex_t* m)
{
    SleepConditionVariableSRW(cv, m, INFINITE, 0);
}
static inline void jqn_cond_signal(jqn_cond_t* cv)    { WakeConditionVariable(cv); }
static inline void jqn_cond_broadcast(jqn_cond_t* cv) { WakeAllConditionVariable(cv); }

static uint64_t jqn_mono_us(void)
{
    static LONGLONG s_freq = 0;
    LONGLONG freq = __atomic_load_n(&s_freq, __ATOMIC_RELAXED);
    if (!freq) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart > 0 ? f.QuadPart : 1;
        __atomic_store_n(&s_freq, freq, __ATOMIC_RELAXED);
    }
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    const uint64_t q = (uint64_t)c.QuadPart;
    const uint64_t f = (uint64_t)freq;
    return (q / f) * 1000000ULL + ((q % f) * 1000000ULL) / f;
}
static inline unsigned long long jqn_mono_ms(void) { return (unsigned long long)(jqn_mono_us() / 1000ULL); }
static inline void jqn_sleep_ms(unsigned ms) { Sleep((DWORD)ms); }
static inline unsigned jqn_hw_threads(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (unsigned)si.dwNumberOfProcessors : 1u;
}
static inline void jqn_deadline(jqn_deadline_t* dl, unsigned usec)
{
    *dl = jqn_mono_us() + (uint64_t)usec;
}
static inline int jqn_cond_timedwait(jqn_cond_t* cv, jqn_mutex_t* m, const jqn_deadline_t* dl)
{
    const uint64_t now = jqn_mono_us();
    if (now >= *dl) return 1;
    const uint64_t rem_us = *dl - now;
    uint64_t ms64 = (rem_us + 999ULL) / 1000ULL;
    if (ms64 == 0) ms64 = 1;
    if (ms64 > 0x7FFFFFFFULL) ms64 = 0x7FFFFFFFULL;
    return SleepConditionVariableSRW(cv, m, (DWORD)ms64, 0) ? 0 : 1;
}
static inline spu_context* jqn_alloc_ctx(void)
{
    return (spu_context*)_aligned_malloc(sizeof(spu_context), 64);
}
#else
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <time.h>

#if defined(__x86_64__) || defined(__i386__)
#define JQN_PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define JQN_PAUSE() __asm__ __volatile__("yield" ::: "memory")
#else
#define JQN_PAUSE() ((void)0)
#endif
static inline void jqn_yield(void) { sched_yield(); }

typedef pthread_mutex_t jqn_mutex_t;
typedef pthread_cond_t  jqn_cond_t;
typedef struct timespec jqn_deadline_t;
#define JQN_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define JQN_COND_INIT  PTHREAD_COND_INITIALIZER

static inline void jqn_mutex_lock(jqn_mutex_t* m)   { pthread_mutex_lock(m); }
static inline void jqn_mutex_unlock(jqn_mutex_t* m) { pthread_mutex_unlock(m); }
static inline void jqn_cond_wait(jqn_cond_t* cv, jqn_mutex_t* m) { pthread_cond_wait(cv, m); }
static inline void jqn_cond_signal(jqn_cond_t* cv)    { pthread_cond_signal(cv); }
static inline void jqn_cond_broadcast(jqn_cond_t* cv) { pthread_cond_broadcast(cv); }
static inline int  jqn_cond_timedwait(jqn_cond_t* cv, jqn_mutex_t* m, const jqn_deadline_t* dl)
{
    return pthread_cond_timedwait(cv, m, dl);
}
static inline uint64_t jqn_mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}
static inline unsigned long long jqn_mono_ms(void)
{
    return (unsigned long long)(jqn_mono_us() / 1000ULL);
}
static inline void jqn_sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, 0);
}
static inline unsigned jqn_hw_threads(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (unsigned)n : 1u;
}
static inline spu_context* jqn_alloc_ctx(void)
{
    void* p = NULL;
    if (posix_memalign(&p, 64, sizeof(spu_context)) == 0) return (spu_context*)p;
    return (spu_context*)malloc(sizeof(spu_context));
}
#endif

#if defined(_MSC_VER)
#define JQN_ALIGN64 __declspec(align(64))
#define JQN_TLS     __declspec(thread)
#else
#define JQN_ALIGN64 __attribute__((aligned(64)))
#define JQN_TLS     __thread
#endif

static int             s_mode = -1;             /* -1 unread, 0 off, n threads */
static int             s_image = 103;
static int             s_sync;                  /* ACV_JQ_NATIVE_SYNC=1: push waits for its job */
static int             s_depth = 40;            /* ACV_JQ_NATIVE_DEPTH: jobs in flight before a push is "full" */
static jqn_fn          s_entry;
static JQN_ALIGN64 jqn_mutex_t s_mu = JQN_MUTEX_INIT;
static jqn_cond_t      s_cv = JQN_COND_INIT;
static uint8_t       (*s_ring)[JQN_DESC_SIZE];
static uint32_t*       s_ring_top;              /* pre-validated stack top per ring slot */
static unsigned        s_head, s_tail;          /* under s_mu: next to push, next to start */
static unsigned        s_base;                  /* under s_mu: oldest job not finished */
static uint8_t*        s_fin;                   /* under s_mu: finished flags, by sequence number */
static int             s_window;                /* ACV_JQ_NATIVE_WINDOW: see jqn_worker */
static int             s_sleepers;              /* under s_mu */
static JQN_ALIGN64 volatile int       s_outstanding;
static JQN_ALIGN64 volatile int       s_flush_armed = 1;
static JQN_ALIGN64 unsigned long long s_done;
static unsigned long long s_declined, s_failed;
static unsigned        s_since_drain, s_max_since_drain;   /* pushes between drained sync points */
static unsigned long long s_full;                           /* pushes answered "full" */
typedef struct JQN_ALIGN64 {
    spu_context* ctx;
    unsigned     cur_seq;
    uint32_t     cur_hole;
    uint8_t      holding;
} JqnWorkerSlot;
static JqnWorkerSlot   s_w[JQN_MAX_THREADS];
static JQN_TLS spu_context* t_jqn_ctx = NULL;
static JQN_TLS int          t_jqn_idx = -1;
static JQN_TLS int          t_ext_holding = 0;
static JQN_TLS uint32_t     t_ext_hole = 0;
static JQN_TLS unsigned     t_ext_seq = 0;
static JQN_TLS int          t_ext_has_seq = 0;
/* SPURS jq_pm external EdgeGeom push-order ring (Issue #21):
 * Enforces strict FIFO push-order ring allocation (0x9B28) and parked-RSX
 * demand-sync across SPURS workers whenever EdgeGeom jobs run on jq_pm
 * (e.g. ACV_JQ_NATIVE=0 / Geometry Threads = Off / 4-thread Auto / fallback). */
static JQN_ALIGN64 jqn_mutex_t s_ext_mu = JQN_MUTEX_INIT;
static uint32_t                s_ext_holes[JQN_RING];
static uint8_t                 s_ext_done[JQN_RING];
static JQN_ALIGN64 unsigned    s_ext_head;
static JQN_ALIGN64 unsigned    s_ext_alloc_next;
/* Ring transactions in push order: s_alloc_next is the seq whose turn it is, s_adone marks
 * jobs that have made theirs (or ended without one), s_alloc_lock is held for the length
 * of one transaction (and to move s_alloc_next), s_w[idx].holding says the thread has it. */
static JQN_ALIGN64 unsigned s_alloc_next;
static uint8_t*             s_adone;
static JQN_ALIGN64 int      s_alloc_lock;
/* Sleepers: s_wcv for the feeder (room in the queue, queue empty), s_acv[seq & 7] for
 * jobs waiting for their ring turn (bucketed to avoid thundering-herd wakeups). The
 * counts are read without the mutex; SEQ_CST Dekker ordering guarantees no lost wakeups,
 * and every wait has a bounded timeout as a safety net. */
#define JQN_ALLOC_BUCKETS 8u
static jqn_mutex_t     s_wmu = JQN_MUTEX_INIT;
#ifdef _WIN32
static jqn_cond_t      s_wcv = JQN_COND_INIT;
static jqn_cond_t      s_acv[JQN_ALLOC_BUCKETS] = {
    JQN_COND_INIT, JQN_COND_INIT,
    JQN_COND_INIT, JQN_COND_INIT,
    JQN_COND_INIT, JQN_COND_INIT,
    JQN_COND_INIT, JQN_COND_INIT,
};
#else
/* Initialized exactly once in jqn_init_conds() before worker start (avoids POSIX
 * double-init UB from calling pthread_cond_init on PTHREAD_COND_INITIALIZER). */
static jqn_cond_t      s_wcv;
static jqn_cond_t      s_acv[JQN_ALLOC_BUCKETS];
static int             s_cond_mono;
static int             s_conds_inited;
#endif
static jqn_mutex_t     s_amu[JQN_ALLOC_BUCKETS] = {
    JQN_MUTEX_INIT, JQN_MUTEX_INIT,
    JQN_MUTEX_INIT, JQN_MUTEX_INIT,
    JQN_MUTEX_INIT, JQN_MUTEX_INIT,
    JQN_MUTEX_INIT, JQN_MUTEX_INIT,
};
static int             s_wwaiters;
static int             s_awaiters[JQN_ALLOC_BUCKETS];
static void jqn_init_conds(void)
{
#ifndef _WIN32
    if (__atomic_load_n(&s_conds_inited, __ATOMIC_ACQUIRE)) return;
    int mono_ok = 0;
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) == 0) {
        if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0 &&
            pthread_cond_init(&s_wcv, &attr) == 0) {
            unsigned built = 0;
            for (; built < JQN_ALLOC_BUCKETS; built++) {
                if (pthread_cond_init(&s_acv[built], &attr) != 0) break;
            }
            if (built == JQN_ALLOC_BUCKETS) {
                mono_ok = 1;
            } else {
                for (unsigned j = 0; j < built; j++) pthread_cond_destroy(&s_acv[j]);
                pthread_cond_destroy(&s_wcv);
            }
        }
        pthread_condattr_destroy(&attr);
    }
    if (mono_ok) {
        s_cond_mono = 1;
    } else {
        s_cond_mono = 0;
        pthread_cond_init(&s_wcv, NULL);
        for (unsigned i = 0; i < JQN_ALLOC_BUCKETS; i++)
            pthread_cond_init(&s_acv[i], NULL);
    }
    __atomic_store_n(&s_conds_inited, 1, __ATOMIC_RELEASE);
#endif
}
static inline void jqn_ensure_conds(void)
{
#ifndef _WIN32
    if (__builtin_expect(__atomic_load_n(&s_conds_inited, __ATOMIC_ACQUIRE) != 0, 1))
        return;
    jqn_mutex_lock(&s_mu);
    jqn_init_conds();
    jqn_mutex_unlock(&s_mu);
#endif
}
/* Wait policy for feeder and alloc-gate waits:
 *   0 = spin (ACV_JQ_NATIVE_SLEEP=0 forces this anywhere)
 *   1 = short-spin (~2.5 us) then sleep on per-seq bucketed condvars (default on <=8
 *       hw threads / Steam Deck where cores are scarce; ACV_JQ_NATIVE_SLEEP=1)
 *   2 = adaptive spin (~30 us next-in-line, ~1 us >=2 behind) + next-in-line pre-wake
 *       (default on >8 hw threads: avoids both futex bubbles and multi-thread spin waste) */
static int jqn_wait_mode(void)
{
    static int v = -1;
    int cur = __atomic_load_n(&v, __ATOMIC_ACQUIRE);
    if (cur < 0) {
        const char* e = getenv("ACV_JQ_NATIVE_SLEEP");
        if (e) {
            int iv = atoi(e);
            cur = (iv <= 0) ? 0 : (iv >= 2 ? 2 : 1);
        } else {
            cur = (jqn_hw_threads() <= 8u) ? 1 : 2;
        }
        __atomic_store_n(&v, cur, __ATOMIC_RELEASE);
    }
    return cur;
}
#ifndef _WIN32
static void jqn_deadline(jqn_deadline_t* ts, unsigned usec)
{
    clock_gettime(s_cond_mono ? CLOCK_MONOTONIC : CLOCK_REALTIME, ts);
    ts->tv_nsec += (long)usec * 1000L;
    while (ts->tv_nsec >= 1000000000L) { ts->tv_nsec -= 1000000000L; ts->tv_sec++; }
}
#endif
static void jqn_wake(jqn_mutex_t* mu, jqn_cond_t* cv, const int* waiters)
{
    if (!__atomic_load_n(waiters, __ATOMIC_SEQ_CST)) return;
    jqn_mutex_lock(mu); jqn_cond_broadcast(cv); jqn_mutex_unlock(mu);
}

static int jqn_desc_ok(const uint8_t* d, uint32_t* top_out)
{
    if (jqn_be32(d + 0x00) != 0u || (jqn_be32(d + 0x04) & ~1u) != s_bin_ea) return 0;
    if (((uint32_t)jqn_be16(d + 0x08) << 4) != s_bin_size) return 0;
    const uint32_t list = jqn_be16(d + 0x0A);
    if (list > 0x40u || (list & 7u)) return 0;                  /* at most 8 elements, in the 256 B */
    if (jqn_be32(d + 0x0C) != 0u) return 0;                     /* eaHighInput */
    const uint32_t io = jqn_be32(d + 0x14), out = jqn_be32(d + 0x18);
    const uint32_t stack = (uint32_t)jqn_be16(d + 0x1C) << 4, scratch = (uint32_t)jqn_be16(d + 0x1E) << 4;
    if (out != 0u || jqn_be32(d + 0x24) != 0u) return 0;        /* no oBuffer, no cache list */
    if (stack != 0u && stack < 0x60u) return 0;                 /* must fit initial 96-byte SPU frame */
    if ((io & 127u) || io > 0x20000u || scratch > 0x30000u) return 0;
    const uint32_t top = s_io_ls + io + scratch + (stack ? stack : 0x2000u);
    if (top > JQN_LIMIT_LS) return 0;
    /* The list has to fit the ioBuffer the header asks for. */
    uint32_t used = 0;
    for (uint32_t i = 0; i < list; i += 8u) {
        const uint32_t raw_w0 = jqn_be32(d + 0x30 + i);
        if (raw_w0 & 0x80000000u) return 0;                     /* stall-and-notify not supported natively */
        const uint32_t sz = raw_w0 & 0x7FFFu, ea = jqn_be32(d + 0x34 + i);
        if (sz > 0x4000u) return 0;                             /* MFC_MAX_DMA_SIZE = 16 KiB */
        if (!sz) continue;
        if (ea < 0x10000u || ea > 0xE0000000u || sz > 0xE0000000u - ea) return 0;
        /* Cell MFC GETL requires 16-byte alignment for transfers >= 16 bytes;
         * rejecting unaligned >=16 B EAs keeps jqn_run's lsa step exact. */
        if (sz >= 16u && (ea & 15u) != 0u) return 0;
        used = ((used + 15u) & ~15u) + (ea & 15u) + sz;
        used = (used + 15u) & ~15u;
    }
    if (used > io) return 0;
    *top_out = top;
    return 1;
}

static void jqn_run(spu_context* ctx, uint32_t top)
{
    uint8_t* ls = ctx->ls;
    const uint8_t* d = ls + JQN_DESC_LS;
    const uint32_t list = jqn_be16(d + 0x0A);
    const uint32_t io = jqn_be32(d + 0x14);
    const uint32_t s_ls = s_io_ls + io;

    /* Input list, as an MFC GETL does it: each element lands at the running LSA with the low
     * four bits of its EA, and the LSA then moves on by the size rounded up to 16. */
    uint32_t lsa = s_io_ls;
    for (uint32_t i = 0; i < list; i += 8u) {
        const uint32_t sz = jqn_be32(d + 0x30 + i) & 0x7FFFu, ea = jqn_be32(d + 0x34 + i);
        if (!sz) continue;
        memcpy(ls + (lsa | (ea & 15u)), vm_base + ea, sz);
        lsa += (sz + 15u) & ~15u;
    }

    uint8_t* c = ls + JQN_CTX_LS;
    memset(c, 0, 0x30);
    jqn_put32(c + 0x00, s_io_ls);                   /* ioBuffer */
    jqn_put32(c + 0x14, 0x20007A10u);               /* sizeJobDescriptor = 2 (256 B), as the PM leaves it */
    jqn_put32(c + 0x18, (list / 8u) << 16);         /* numIoBuffer, numCacheBuffer = 0 */
    jqn_put32(c + 0x1C, s_ls);                      /* oBuffer */
    jqn_put32(c + 0x20, s_ls);                      /* sBuffer */
    /* dmaTag 0, eaJobDescriptor 0 */

    const uint32_t sp = top - 0x60u;
    memset(ls + sp, 0, 0x60);
    memset(ctx->gpr, 0, sizeof ctx->gpr);
    ctx->gpr[0]._u32[0] = JQN_RETURN_LS;
    ctx->gpr[1]._u32[0] = sp;
    ctx->gpr[1]._u32[1] = sp - (s_ls + ((uint32_t)jqn_be16(d + 0x1E) << 4));
    ctx->gpr[3]._u32[0] = JQN_CTX_LS;
    ctx->gpr[4]._u32[0] = JQN_DESC_LS;
    ctx->pc = JQN_BIN_LS;
    ctx->status = 0;
    ctx->stop_code = 0;
    spu_run_with_halt(s_entry, ctx);
    if ((ctx->pc & 0x3FFFFu) != JQN_RETURN_LS) {
        const unsigned long long n = __atomic_add_fetch(&s_failed, 1, __ATOMIC_RELAXED);
        if (n <= 8)
            fprintf(stderr, "[acv-jqn] job did not return: pc=0x%05X status=0x%X stop=0x%X\n",
                    ctx->pc & 0x3FFFFu, (unsigned)ctx->status, (unsigned)ctx->stop_code);
    }
}

static void jqn_alloc_lock(void)
{
    unsigned spins = 0;
    for (;;) {
        if (!__atomic_load_n(&s_alloc_lock, __ATOMIC_RELAXED) &&
            !__atomic_exchange_n(&s_alloc_lock, 1, __ATOMIC_ACQUIRE))
            return;
        if (++spins < 200u) JQN_PAUSE(); else jqn_yield();
    }
}
/* The thread's job has made its transaction, or is over. Marks it and moves the turn on
 * past every job that is done. Takes the lock unless the thread holds it. */
static void jqn_alloc_release(unsigned idx, unsigned seq)
{
    if (!s_adone) return;
    if (!s_w[idx].holding) {
        if ((int)(seq - __atomic_load_n(&s_alloc_next, __ATOMIC_ACQUIRE)) < 0) return;   /* turn already given up */
        jqn_alloc_lock();
    }
    unsigned next = s_alloc_next;
    int advanced = 0;
    if ((int)(seq - next) >= 0) {
        s_adone[seq & (JQN_RING - 1u)] = 1;
        while (s_adone[next & (JQN_RING - 1u)]) s_adone[next++ & (JQN_RING - 1u)] = 0;
        __atomic_store_n(&s_alloc_next, next, __ATOMIC_SEQ_CST);
        advanced = 1;
    }
    s_w[idx].holding = 0;
    __atomic_store_n(&s_alloc_lock, 0, __ATOMIC_RELEASE);
    if (advanced) {
        const unsigned b = next & (JQN_ALLOC_BUCKETS - 1u);
        jqn_wake(&s_amu[b], &s_acv[b], &s_awaiters[b]);
        /* In adaptive mode (wm >= 2), pre-wake the worker that just became
         * next-in-line (gap == 1) while `next` runs, hiding futex wakeup
         * latency behind `next`'s transaction without spinning workers >= 2 behind. */
        if (jqn_wait_mode() >= 2) {
            const unsigned b1 = (next + 1u) & (JQN_ALLOC_BUCKETS - 1u);
            jqn_wake(&s_amu[b1], &s_acv[b1], &s_awaiters[b1]);
        }
    }
}

static void jqn_worker_main(unsigned idx)
{
    spu_context* ctx = __atomic_load_n(&s_w[idx].ctx, __ATOMIC_ACQUIRE);
    if (!ctx) return;
    t_jqn_ctx = ctx;
    t_jqn_idx = (int)idx;

    /* A job may start only while it is within s_window of the oldest unfinished one.
     *
     * The RSX consumes geometry in push order and parks on the slot of a job that has not
     * finished; jobs take Edge output-buffer space in the order they happen to run. If one
     * thread is descheduled in the middle of a job, the others can run every newer job in
     * the queue past it and fill the buffer with output the RSX cannot reach yet. The stalled
     * job then waits for space (job 0x82B8) that only its own completion can free, and the
     * picture freezes. Sony's policy module cannot overtake by more than the two jobs each
     * SPU holds, so that is the bound kept here. */
    jqn_mutex_lock(&s_mu);
    for (;;) {
        while (s_head == s_tail || s_tail - s_base >= (unsigned)s_window) {
            s_sleepers++;
            jqn_cond_wait(&s_cv, &s_mu);
            s_sleepers--;
        }
        const unsigned seq = s_tail++;
        const unsigned slot = seq & (JQN_RING - 1u);
        const uint32_t top = s_ring_top[slot];
        memcpy(ctx->ls + JQN_DESC_LS, s_ring[slot], JQN_DESC_SIZE);
        s_w[idx].cur_seq  = seq;
        s_w[idx].cur_hole = jqn_be32(ctx->ls + JQN_DESC_LS + 0x74);
        jqn_mutex_unlock(&s_mu);
        jqn_run(ctx, top);
        jqn_alloc_release(idx, seq);   /* a job that made no transaction gives up its turn here */
        __atomic_fetch_add(&s_done, 1, __ATOMIC_RELAXED);
        jqn_mutex_lock(&s_mu);
        s_fin[slot] = 1;
        const unsigned base0 = s_base;
        while (s_base != s_tail && s_fin[s_base & (JQN_RING - 1u)]) s_fin[s_base++ & (JQN_RING - 1u)] = 0;
        if (s_base != base0 && s_sleepers) jqn_cond_broadcast(&s_cv);
        __atomic_fetch_sub(&s_outstanding, 1, __ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&s_wwaiters, __ATOMIC_SEQ_CST) != 0, 0)) {
            jqn_mutex_unlock(&s_mu);
            jqn_wake(&s_wmu, &s_wcv, &s_wwaiters);
            jqn_mutex_lock(&s_mu);
        }
    }
}

static void jqn_watchdog_main(void);

#ifdef _WIN32
static DWORD WINAPI jqn_worker_entry(LPVOID arg)
{
    ps3_win_prefer_pcores(GetCurrentThread());
    jqn_worker_main((unsigned)(uintptr_t)arg);
    return 0;
}
static DWORD WINAPI jqn_watchdog_entry(LPVOID arg)
{
    (void)arg;
    jqn_watchdog_main();
    return 0;
}
#else
static void* jqn_worker_entry(void* arg)
{
    jqn_worker_main((unsigned)(uintptr_t)arg);
    return 0;
}
static void* jqn_watchdog_entry(void* arg)
{
    (void)arg;
    jqn_watchdog_main();
    return 0;
}
#endif

static int jqn_start(void)
{
    jqn_select_title_params();
    const char* e = getenv("ACV_JQ_NATIVE");
    int n = e ? atoi(e) : 0;
    if (n <= 0 || !vm_base) return 0;
    if (n > JQN_MAX_THREADS) n = JQN_MAX_THREADS;
    int img_override = 0;
    if ((e = getenv("ACV_JQ_NATIVE_IMG")) != 0) { s_image = atoi(e); img_override = 1; }
    s_sync = getenv("ACV_JQ_NATIVE_SYNC") ? 1 : 0;
    if ((e = getenv("ACV_JQ_NATIVE_DEPTH")) != 0 && atoi(e) > 0) s_depth = atoi(e);
    if (s_depth > (int)JQN_RING / 2) s_depth = (int)JQN_RING / 2;
    s_entry = spu_lookup(JQN_BIN_LS, s_image);
    if (!s_entry && !img_override) {
        /* jq_edgegeom_a is image 103 when optional fmod_msmp3 occupies 102,
         * and image 102 when flashMP3.pic was not present at setup time. */
        const int alt = (s_image == 103) ? 102 : 103;
        jqn_fn alt_entry = spu_lookup(JQN_BIN_LS, alt);
        if (alt_entry) {
            s_image = alt;
            s_entry = alt_entry;
        }
    }
    if (!s_entry) {
        fprintf(stderr, "[acv-jqn] no lifted entry at 0x%05X in image %d: staying off\n", JQN_BIN_LS, s_image);
        return 0;
    }
    s_window = 2 * n;
    if ((e = getenv("ACV_JQ_NATIVE_WINDOW")) != 0 && atoi(e) > 0) s_window = atoi(e);
    if (s_window > (int)JQN_RING) s_window = (int)JQN_RING;
    s_ring = malloc((size_t)JQN_RING * JQN_DESC_SIZE);
    s_ring_top = malloc((size_t)JQN_RING * sizeof(uint32_t));
    s_fin = calloc(JQN_RING, 1);
    s_adone = calloc(JQN_RING, 1);
    if (!s_ring || !s_ring_top || !s_fin || !s_adone) return 0;
    /* Pre-allocate worker contexts before spawning threads so an OOM can never
     * publish a positive worker count whose thread immediately exits and hangs
     * queued jobs. */
    for (int i = 0; i < n; i++) {
        spu_context* ctx = jqn_alloc_ctx();
        if (!ctx) { n = i; break; }
        memset(ctx, 0, sizeof *ctx);
        spu_context_init(ctx, 0);
        ctx->image_id = s_image;
        ctx->spu_id = 0x4A510000u + (unsigned)i;
        memcpy(ctx->ls + JQN_BIN_LS, vm_base + s_bin_ea, s_bin_size);
        ctx->resident_code[0].image_id = s_image;
        ctx->resident_code[0].lsa = JQN_BIN_LS;
        ctx->resident_code[0].size = s_bin_size;
        __atomic_store_n(&s_w[i].ctx, ctx, __ATOMIC_RELEASE);
    }
    if (n <= 0) {
        fprintf(stderr, "[acv-jqn] failed to allocate worker contexts: staying off\n");
        return 0;
    }
    jqn_init_conds();
#ifdef _WIN32
    /* Match lv2_register.c's 16 MB reserved stack for lifted SPU call chains. */
    const SIZE_T stack_reserve = (SIZE_T)16u * 1024u * 1024u;
    for (int i = 0; i < n; i++) {
        HANDLE h = CreateThread(NULL, stack_reserve, jqn_worker_entry, (LPVOID)(uintptr_t)i,
                                STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!h) { n = i; break; }
        CloseHandle(h);
    }
    if (n > 0 && getenv("ACV_JQ_NATIVE_STATS")) {
        HANDLE h = CreateThread(NULL, 0, jqn_watchdog_entry, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }
#else
    for (int i = 0; i < n; i++) {
        pthread_t t;
        if (pthread_create(&t, 0, jqn_worker_entry, (void*)(uintptr_t)i) != 0) { n = i; break; }
        pthread_detach(t);
    }
    if (n > 0 && getenv("ACV_JQ_NATIVE_STATS")) {
        pthread_t t;
        if (pthread_create(&t, 0, jqn_watchdog_entry, 0) == 0) pthread_detach(t);
    }
#endif
    if (n <= 0) {
        fprintf(stderr, "[acv-jqn] failed to start worker threads: staying off\n");
        return 0;
    }
    const int wm = jqn_wait_mode();
    fprintf(stderr, "[acv-jqn] native geometry job runner: %d threads, bin=0x%08X (0x%X), image %d, depth %d, window %d, wait %s%s\n",
            n, s_bin_ea, s_bin_size, s_image, s_depth, s_window,
            wm == 0 ? "spin" : (wm == 1 ? "sleep" : "adaptive"),
            s_sync ? ", synchronous" : "");
    return n;
}

/* The push hook's question: 1 = taken (the push is done), 0 = not ours, push it normally,
 * 2 = ours but the queue is full (EAGAIN).
 *
 * The depth limit is not a tuning detail. The game flushes what it has drawn to the RSX only
 * when a push reports the queue full (or it reaches a sync), and a job that finds the shared
 * Edge output buffer full waits for the RSX to free it (job 0x82B8). With no limit the ring
 * consumer runs a frame ahead of the flush, the buffer fills, and jobs, consumer and RSX all
 * wait on each other: a frozen picture 10-20 s into Story 00's intro. The real queue reaches
 * about 43 jobs in flight there. */
int acv_jqn_submit(const uint8_t* desc, uint32_t size)
{
    int mode = __atomic_load_n(&s_mode, __ATOMIC_ACQUIRE);
    if (mode < 0) {
        jqn_mutex_lock(&s_mu);
        mode = __atomic_load_n(&s_mode, __ATOMIC_RELAXED);
        if (mode < 0) {
            mode = jqn_start();
            __atomic_store_n(&s_mode, mode, __ATOMIC_RELEASE);
        }
        jqn_mutex_unlock(&s_mu);
    }
    if (!mode) return 0;
    uint32_t top;
    if (size != JQN_DESC_SIZE || !jqn_desc_ok(desc, &top)) {
        const unsigned long long n = __atomic_add_fetch(&s_declined, 1, __ATOMIC_RELAXED);
        if (n <= 8) {
            if (desc && size >= 0x1Cu) {
                fprintf(stderr, "[acv-jqn] declined a push: size=%u bin=0x%08X binsize=0x%X list=%u io=0x%X out=0x%X\n",
                        size, jqn_be32(desc + 4), (unsigned)jqn_be16(desc + 8) << 4, (unsigned)jqn_be16(desc + 10),
                        jqn_be32(desc + 0x14), jqn_be32(desc + 0x18));
            } else {
                fprintf(stderr, "[acv-jqn] declined a push: size=%u (too small to decode)\n", size);
            }
        }
        return 0;
    }
    if (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) >= s_depth) {
        __atomic_fetch_add(&s_full, 1, __ATOMIC_RELAXED);
        return 2;
    }
    jqn_mutex_lock(&s_mu);
    if (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) >= s_depth) {
        jqn_mutex_unlock(&s_mu);
        __atomic_fetch_add(&s_full, 1, __ATOMIC_RELAXED);
        return 2;
    }
    if (s_head - s_tail >= JQN_RING) { jqn_mutex_unlock(&s_mu); return 2; }
    const unsigned slot = s_head & (JQN_RING - 1u);
    memcpy(s_ring[slot], desc, JQN_DESC_SIZE);
    s_ring_top[slot] = top;
    const unsigned head_now = ++s_head;
    __atomic_fetch_add(&s_outstanding, 1, __ATOMIC_RELEASE);
    __atomic_fetch_add(&s_since_drain, 1, __ATOMIC_RELAXED);
    if (s_sleepers) jqn_cond_signal(&s_cv);
    jqn_mutex_unlock(&s_mu);
    if (s_sync)
        while (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) != 0) jqn_yield();

    { static unsigned long long s_t0, s_last;
      if ((head_now & 0xFFFu) == 0) {
          const unsigned long long now = jqn_mono_ms();
          if (now - s_t0 >= 2000u) {
              const unsigned long long done = __atomic_load_n(&s_done, __ATOMIC_RELAXED);
              if (s_t0 && getenv("ACV_JQ_NATIVE_STATS"))
                  fprintf(stderr, "[acv-jqn] %.0f jobs/s, declined %llu, failed %llu, full answers %llu, "
                          "most pushes between drained syncs %u\n",
                          (double)(done - s_last) * 1000.0 / (double)(now - s_t0),
                          __atomic_load_n(&s_declined, __ATOMIC_RELAXED), __atomic_load_n(&s_failed, __ATOMIC_RELAXED),
                          __atomic_load_n(&s_full, __ATOMIC_RELAXED),
                          __atomic_load_n(&s_max_since_drain, __ATOMIC_RELAXED));
              s_t0 = now; s_last = done;
          }
      } }
    return 1;
}

static int jqn_wait_until(int limit, unsigned usec)
{
    if (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) <= 0) return 0;
    if (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) < limit) return 1;
    const int wm = jqn_wait_mode();
    if (wm == 0) {
        const uint64_t dl_us = jqn_mono_us() + (uint64_t)usec;
        unsigned spin = 16u;
        unsigned iter = 0u;
        for (;;) {
            for (unsigned k = 0; k < spin; k++) JQN_PAUSE();
            if (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) < limit) return 1;
            if (spin < 256u) {
                spin <<= 1;
            } else if ((++iter & 7u) == 0u) {
                if (jqn_mono_us() >= dl_us) break;
                jqn_yield();
            }
        }
        return __atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) < limit;
    }
    /* Hybrid spin-then-sleep: catch fast completions lock-free before sleeping. */
    const unsigned spin_max = (wm >= 2) ? 192u : 128u;
    for (unsigned k = 0; k < spin_max; k++) {
        JQN_PAUSE();
        if (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) < limit) return 1;
    }
    jqn_deadline_t dl; jqn_deadline(&dl, usec);
    jqn_mutex_lock(&s_wmu);
    __atomic_add_fetch(&s_wwaiters, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&s_outstanding, __ATOMIC_SEQ_CST) >= limit)
        if (jqn_cond_timedwait(&s_wcv, &s_wmu, &dl) != 0) break;
    __atomic_sub_fetch(&s_wwaiters, 1, __ATOMIC_SEQ_CST);
    jqn_mutex_unlock(&s_wmu);
    return __atomic_load_n(&s_outstanding, __ATOMIC_SEQ_CST) < limit;
}
/* The feeder's waits (acv_spu_hooks.c): room for a push, or every job finished.
 * When SPU_0001 pushes EdgeGeom jobs in a burst at 0xB6A0, hitting s_depth (40) is
 * supposed to return EAGAIN immediately so SPU_0001 runs 0x3100 (flushing RSX put
 * for parallel FIFO/GPU execution) and then drains the batch once in Port2TrySync.
 * Blocking SPU_0001 inside wait_space on that first full push withheld the RSX flush
 * and caused ~35,000 single-slot futex ping-pongs/sec. Return 0 immediately once per
 * full batch so 0xB6A0 flushes RSX; if a caller retries Push directly without TrySync
 * (s_flush_armed == 0), wait normally so it never busy-spins. */
int acv_jqn_wait_space(unsigned usec)
{
    if (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) < s_depth) return 1;
    if (__atomic_exchange_n(&s_flush_armed, 0, __ATOMIC_ACQ_REL) != 0) return 0;
    return jqn_wait_until(s_depth, usec);
}
int acv_jqn_wait_drained(unsigned usec)
{
    const int ok = jqn_wait_until(1, usec);
    if (ok) __atomic_store_n(&s_flush_armed, 1, __ATOMIC_RELEASE);
    return ok;
}

/* Record an EdgeGeom 256-byte descriptor about to enter SPURS Port2 (Issue #21).
 * Idempotent if the same hole_ea is retried after an EAGAIN/BUSY push, and
 * clears any orphaned pre-push ticket when port_idle indicates zero in-flight
 * SPURS jobs on the producer's Port2. */
void acv_jqn_ext_push(const uint8_t* desc, uint32_t size, int port_idle)
{
    if (!desc || size != JQN_DESC_SIZE) return;
    const uint32_t bin_ea = jqn_be32(desc + 0x04) & ~1u;
    const uint32_t bin_sz = (uint32_t)jqn_be16(desc + 0x08) << 4;
    const int is_edge =
        (jqn_be32(desc + 0x00) == 0u) &&
        ((bin_ea == JQN_BIN_EA && bin_sz == JQN_BIN_SIZE) ||
         (bin_ea == JQN_ACVD_BIN_EA && bin_sz == JQN_ACVD_BIN_SIZE));
    if (!is_edge) return;
    const uint32_t hole_ea = jqn_be32(desc + 0x74);
    if (hole_ea < 0x10000u) return;

    jqn_ensure_conds();
    jqn_mutex_lock(&s_ext_mu);
    unsigned next = __atomic_load_n(&s_ext_alloc_next, __ATOMIC_RELAXED);
    const unsigned head = s_ext_head;
    if (port_idle && head != next) {
        for (unsigned s = next; s != head; s++) {
            const unsigned idx = s & (JQN_RING - 1u);
            s_ext_done[idx]  = 0u;
            s_ext_holes[idx] = 0u;
        }
        next = head;
        __atomic_store_n(&s_ext_alloc_next, next, __ATOMIC_SEQ_CST);
    } else if (head != next) {
        for (unsigned s = next; s != head; s++) {
            const unsigned idx = s & (JQN_RING - 1u);
            if (!s_ext_done[idx] && s_ext_holes[idx] == hole_ea) {
                jqn_mutex_unlock(&s_ext_mu);
                return;
            }
        }
    }
    if (head - next >= JQN_RING) {
        const unsigned old = next & (JQN_RING - 1u);
        s_ext_done[old]  = 0u;
        s_ext_holes[old] = 0u;
        next++;
        __atomic_store_n(&s_ext_alloc_next, next, __ATOMIC_SEQ_CST);
    }
    const unsigned slot = head & (JQN_RING - 1u);
    s_ext_holes[slot] = hole_ea;
    s_ext_done[slot]  = 0u;
    __atomic_store_n(&s_ext_head, head + 1u, __ATOMIC_RELEASE);
    jqn_mutex_unlock(&s_ext_mu);
}

static void jqn_ext_wake_next(unsigned next)
{
    const unsigned b = next & (JQN_ALLOC_BUCKETS - 1u);
    jqn_wake(&s_amu[b], &s_acv[b], &s_awaiters[b]);
    if (jqn_wait_mode() >= 2) {
        const unsigned b1 = (next + 1u) & (JQN_ALLOC_BUCKETS - 1u);
        jqn_wake(&s_amu[b1], &s_acv[b1], &s_awaiters[b1]);
    }
}

static void jqn_ext_release_seq(unsigned seq)
{
    unsigned next = 0u;
    int advanced = 0;
    jqn_mutex_lock(&s_ext_mu);
    next = __atomic_load_n(&s_ext_alloc_next, __ATOMIC_RELAXED);
    const unsigned head = s_ext_head;
    if ((int)(seq - next) >= 0 && (int)(head - seq) > 0) {
        s_ext_done[seq & (JQN_RING - 1u)] = 1u;
        while (next != head && s_ext_done[next & (JQN_RING - 1u)]) {
            const unsigned idx = next & (JQN_RING - 1u);
            s_ext_done[idx]  = 0u;
            s_ext_holes[idx] = 0u;
            next++;
        }
        if (next != __atomic_load_n(&s_ext_alloc_next, __ATOMIC_RELAXED)) {
            __atomic_store_n(&s_ext_alloc_next, next, __ATOMIC_SEQ_CST);
            advanced = 1;
        }
    }
    jqn_mutex_unlock(&s_ext_mu);
    if (advanced) jqn_ext_wake_next(next);
}

/* Called at jq_edgegeom epilogue (0x0128 -> 0x7D28 / 0x344A8 / 0x34428) so SPURS
 * jobs that culled 100% of triangles (skipping 0x9B28) still retire their FIFO
 * ticket and wake the next job in push order. */
void acv_jqn_ext_job_end(spu_context* ctx, uint32_t hole_ea)
{
    const int t = t_jqn_idx;
    if (t >= 0 && t_jqn_ctx == ctx) return;
    if (__builtin_expect(t_ext_holding != 0, 0)) {
        const int had_seq = t_ext_has_seq;
        const unsigned seq = t_ext_seq;
        t_ext_holding = 0;
        t_ext_hole    = 0u;
        t_ext_has_seq = 0;
        __atomic_store_n(&s_alloc_lock, 0, __ATOMIC_RELEASE);
        if (had_seq) jqn_ext_release_seq(seq);
        return;
    }
    if (hole_ea < 0x10000u) return;
    if (__atomic_load_n(&s_ext_head, __ATOMIC_ACQUIRE) ==
        __atomic_load_n(&s_ext_alloc_next, __ATOMIC_ACQUIRE))
        return;

    unsigned next = 0u;
    int advanced = 0;
    jqn_mutex_lock(&s_ext_mu);
    next = __atomic_load_n(&s_ext_alloc_next, __ATOMIC_RELAXED);
    const unsigned head = s_ext_head;
    for (unsigned s = next; s != head; s++) {
        const unsigned idx = s & (JQN_RING - 1u);
        if (!s_ext_done[idx] && s_ext_holes[idx] == hole_ea) {
            s_ext_done[idx] = 1u;
            while (next != head && s_ext_done[next & (JQN_RING - 1u)]) {
                const unsigned nidx = next & (JQN_RING - 1u);
                s_ext_done[nidx]  = 0u;
                s_ext_holes[nidx] = 0u;
                next++;
            }
            if (next != __atomic_load_n(&s_ext_alloc_next, __ATOMIC_RELAXED)) {
                __atomic_store_n(&s_ext_alloc_next, next, __ATOMIC_SEQ_CST);
                advanced = 1;
            }
            break;
        }
    }
    jqn_mutex_unlock(&s_ext_mu);
    if (advanced) jqn_ext_wake_next(next);
}

/* A job enters its ring transaction (acv_edge_hooks.c says why): wait for its turn in push
 * order, then for the transaction lock. A second transaction by the same job only takes the
 * lock. ACV_JQ_NATIVE_ALLOC_ORDER=0 turns it off (stray polygons and freezes: comparison
 * only). Returns 1 for a runner job. */
int acv_jqn_alloc_gate(spu_context* ctx)
{
    static int on = -1;
    int enabled = __atomic_load_n(&on, __ATOMIC_ACQUIRE);
    if (__builtin_expect(enabled < 0, 0)) {
        const char* e = getenv("ACV_JQ_NATIVE_ALLOC_ORDER");
        enabled = (e && atoi(e) == 0) ? 0 : 1;
        __atomic_store_n(&on, enabled, __ATOMIC_RELEASE);
    }
    const int t = t_jqn_idx;
    if (__builtin_expect(!enabled, 0)) return 0;
    if (__builtin_expect(t < 0 || t_jqn_ctx != ctx, 0)) {
        /* SPURS jq_pm worker entering 0x9B28: wait for its recorded FIFO push
         * ticket (matched by hole_ea in r85) before taking s_alloc_lock so 4
         * SPURS workers cannot allocate across the 512 KB output ring wrap out
         * of push order and rewind RSX label 0x860 (Issue #21). */
        if (t_ext_holding) return 0;
        const uint32_t hole_ea = ctx ? ctx->gpr[85]._u32[0] : 0u;
        unsigned seq = 0u;
        int has_seq = 0;
        if (hole_ea >= 0x10000u &&
            __atomic_load_n(&s_ext_head, __ATOMIC_ACQUIRE) !=
            __atomic_load_n(&s_ext_alloc_next, __ATOMIC_ACQUIRE)) {
            jqn_mutex_lock(&s_ext_mu);
            const unsigned next = __atomic_load_n(&s_ext_alloc_next, __ATOMIC_RELAXED);
            const unsigned head = s_ext_head;
            for (unsigned s = next; s != head; s++) {
                const unsigned idx = s & (JQN_RING - 1u);
                if (!s_ext_done[idx] && s_ext_holes[idx] == hole_ea) {
                    seq = s;
                    has_seq = 1;
                    break;
                }
            }
            jqn_mutex_unlock(&s_ext_mu);
        }
        if (has_seq) {
            jqn_ensure_conds();
            const int wm = jqn_wait_mode();
            const unsigned b = seq & (JQN_ALLOC_BUCKETS - 1u);
            unsigned spins = 0u;
            unsigned last_next = __atomic_load_n(&s_ext_alloc_next, __ATOMIC_ACQUIRE);
            uint64_t stall_t0 = 0ULL;
            for (;;) {
                const unsigned cur_next = __atomic_load_n(&s_ext_alloc_next, __ATOMIC_ACQUIRE);
                const int gap = (int)(seq - cur_next);
                if (gap <= 0) break;
                if (cur_next != last_next || __atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE) != 0) {
                    last_next = cur_next;
                    stall_t0 = 0ULL;
                }
                if (wm == 0) {
                    if (++spins < 2000u) { JQN_PAUSE(); continue; }
                    jqn_yield();
                } else {
                    const unsigned spin_lim = (gap == 1) ? ((wm >= 2) ? 256u : 128u) : 64u;
                    if (++spins < spin_lim) { JQN_PAUSE(); continue; }
                    jqn_deadline_t dl; jqn_deadline(&dl, 1000u);
                    jqn_mutex_lock(&s_amu[b]);
                    __atomic_add_fetch(&s_awaiters[b], 1, __ATOMIC_SEQ_CST);
                    if ((int)(seq - __atomic_load_n(&s_ext_alloc_next, __ATOMIC_SEQ_CST)) > 0)
                        jqn_cond_timedwait(&s_acv[b], &s_amu[b], &dl);
                    __atomic_sub_fetch(&s_awaiters[b], 1, __ATOMIC_SEQ_CST);
                    jqn_mutex_unlock(&s_amu[b]);
                }
                spins = 0u;
                if (__atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE) == 0 &&
                    __atomic_load_n(&s_ext_alloc_next, __ATOMIC_ACQUIRE) == last_next) {
                    const uint64_t now_us = jqn_mono_us();
                    if (!stall_t0) {
                        stall_t0 = now_us;
                    } else if (now_us - stall_t0 >= 50000ULL) {
                        int skipped = 0;
                        unsigned wake_seq = seq;
                        jqn_mutex_lock(&s_ext_mu);
                        unsigned n0 = __atomic_load_n(&s_ext_alloc_next, __ATOMIC_RELAXED);
                        if (n0 == last_next && (int)(seq - n0) > 0 &&
                            __atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE) == 0) {
                            while ((int)(seq - n0) > 0 && n0 != s_ext_head) {
                                const unsigned nidx = n0 & (JQN_RING - 1u);
                                s_ext_done[nidx]  = 0u;
                                s_ext_holes[nidx] = 0u;
                                n0++;
                            }
                            while (n0 != s_ext_head && s_ext_done[n0 & (JQN_RING - 1u)]) {
                                const unsigned nidx = n0 & (JQN_RING - 1u);
                                s_ext_done[nidx]  = 0u;
                                s_ext_holes[nidx] = 0u;
                                n0++;
                            }
                            __atomic_store_n(&s_ext_alloc_next, n0, __ATOMIC_SEQ_CST);
                            wake_seq = n0;
                            skipped = 1;
                        }
                        jqn_mutex_unlock(&s_ext_mu);
                        if (skipped) {
                            static int s_warned;
                            if (!__atomic_exchange_n(&s_warned, 1, __ATOMIC_RELAXED))
                                fprintf(stderr, "[acv-jqn] warning: skipped orphaned SPURS ticket %u -> %u\n",
                                        last_next, wake_seq);
                            jqn_ext_wake_next(wake_seq);
                            break;
                        }
                        stall_t0 = 0ULL;
                    }
                }
            }
        }
        jqn_alloc_lock();
        t_ext_holding = 1;
        t_ext_hole    = hole_ea;
        t_ext_seq     = seq;
        t_ext_has_seq = has_seq;
        return 0;
    }
    if (__builtin_expect(s_w[t].holding != 0, 0)) return 1;
    const unsigned seq = s_w[t].cur_seq;
    const unsigned next0 = __atomic_load_n(&s_alloc_next, __ATOMIC_ACQUIRE);
    if (__builtin_expect((int)(seq - next0) < 0, 0)) {
        static int warned;
        if (!__atomic_exchange_n(&warned, 1, __ATOMIC_RELAXED))
            fprintf(stderr, "[acv-jqn] warning: job seq %u re-entered ring allocator after turn passed (next %u)\n",
                    seq, next0);
    }
    const int wm = jqn_wait_mode();
    const unsigned b = seq & (JQN_ALLOC_BUCKETS - 1u);
    unsigned spins = 0;
    for (;;) {
        const int gap = (int)(seq - __atomic_load_n(&s_alloc_next, __ATOMIC_ACQUIRE));
        if (gap <= 0) break;
        if (wm == 0) {
            if (++spins < 2000u) JQN_PAUSE(); else jqn_yield();
            continue;
        }
        /* Only spin the full budget when literally next in line (gap == 1).
         * Workers 2+ slots behind sleep quickly on their own seq bucket so they
         * do not burn cores or wake spuriously when earlier turns complete. */
        const unsigned spin_lim = (gap == 1) ? ((wm >= 2) ? 256u : 128u) : 64u;
        if (++spins < spin_lim) { JQN_PAUSE(); continue; }
        jqn_deadline_t dl; jqn_deadline(&dl, 1000u);
        jqn_mutex_lock(&s_amu[b]);
        __atomic_add_fetch(&s_awaiters[b], 1, __ATOMIC_SEQ_CST);
        if ((int)(seq - __atomic_load_n(&s_alloc_next, __ATOMIC_SEQ_CST)) > 0)
            jqn_cond_timedwait(&s_acv[b], &s_amu[b], &dl);
        __atomic_sub_fetch(&s_awaiters[b], 1, __ATOMIC_SEQ_CST);
        jqn_mutex_unlock(&s_amu[b]);
        spins = 0;
    }
    jqn_alloc_lock();
    s_w[t].holding = 1;
    return 1;
}

/* The transaction is over (the function's exit). */
void acv_jqn_alloc_done(spu_context* ctx)
{
    const int t = t_jqn_idx;
    if (__builtin_expect(t < 0 || t_jqn_ctx != ctx, 0)) {
        if (t_ext_holding) {
            const int had_seq = t_ext_has_seq;
            const unsigned seq = t_ext_seq;
            t_ext_holding = 0;
            t_ext_hole    = 0u;
            t_ext_has_seq = 0;
            __atomic_store_n(&s_alloc_lock, 0, __ATOMIC_RELEASE);
            if (had_seq) jqn_ext_release_seq(seq);
        }
        return;
    }
    if (s_w[t].holding) jqn_alloc_release((unsigned)t, s_w[t].cur_seq);
}

/* Whether the RSX is parked on the hole of the job this context is running: it has then
 * drawn the output of every job pushed before this one. Asked by the job's ring wait
 * (acv_edge_hooks.c), which runs inside the job's transaction. The hole's address is in
 * the descriptor at 0x74 (or r85 inside 0x9B28 for FIFO-ordered SPURS jq_pm workers). */
int acv_jqn_rsx_parked(spu_context* ctx)
{
    extern uint32_t g_gcm_park_ea;       /* cellGcmSys.c: where the FIFO walker waits for a patch */
    extern uint32_t g_gcm_park_sync_req; /* cellGcmSys.c: demand-sync request from full-ring worker */
    extern uint32_t g_gcm_park_synced;   /* cellGcmSys.c: park EA after FIFO ran GCM_RSX_SYNC() */
    const int t = t_jqn_idx;
    uint32_t hole = 0u;
    if (__builtin_expect(t < 0 || t_jqn_ctx != ctx, 0)) {
        if (!t_ext_holding) return 0;
        hole = t_ext_hole;
    } else {
        hole = s_w[t].cur_hole;
    }
    if (hole < 0x10000u)
        return 0;
    if (__atomic_load_n(&g_gcm_park_ea, __ATOMIC_ACQUIRE) != hole) {
        /* If RSX_FIFO is still draining earlier draw commands while the EdgeGeom
         * output ring is full, do a brief L1-cached read-only pause poll (~4-5 us
         * total, zero OS timer oversleep) watching for either the RSX label in
         * r24 (0x20000860 / 0x20000810) to advance or RSX_FIFO to park on `hole`.
         * Cuts 200k cross-CCD MFC_GET spin storms on dual-CCD Ryzen Windows hosts
         * by ~500x even for existing player-compiled overedv_game.dll modules. */
        const uint32_t lbl_ea = ctx ? ctx->gpr[24]._u32[0] : 0u;
        if (vm_base && (lbl_ea & 0xFFFF0003u) == 0x20000000u) {
            const uint32_t* const lbl_ptr = (const uint32_t*)(vm_base + lbl_ea);
            const uint32_t init_raw = __atomic_load_n(lbl_ptr, __ATOMIC_RELAXED);
            for (int round = 0; round < 8; ++round) {
                for (int k = 0; k < 64; ++k) JQN_PAUSE();
                if (__atomic_load_n(&g_gcm_park_ea, __ATOMIC_ACQUIRE) == hole)
                    break;
                if (__atomic_load_n(lbl_ptr, __ATOMIC_ACQUIRE) != init_raw)
                    return 0;
            }
        }
        if (__atomic_load_n(&g_gcm_park_ea, __ATOMIC_ACQUIRE) != hole)
            return 0;
    }
    if (__atomic_load_n(&g_gcm_park_synced, __ATOMIC_ACQUIRE) == hole)
        return 1;
    /* Ask the parked FIFO thread to drain vpj/VF_ONCE before we overwrite the Edge ring. */
    __atomic_add_fetch(&g_gcm_park_sync_req, 1u, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&g_gcm_park_ea, __ATOMIC_ACQUIRE) == hole &&
           __atomic_load_n(&g_gcm_park_synced, __ATOMIC_ACQUIRE) != hole) {
        jqn_yield();
    }
    const int ok = (__atomic_load_n(&g_gcm_park_synced, __ATOMIC_ACQUIRE) == hole);
    __atomic_sub_fetch(&g_gcm_park_sync_req, 1u, __ATOMIC_RELEASE);
    return ok;
}

/* How many native jobs have been pushed and not finished. Called from the Port2TrySync
 * hook, so a zero here is a point where the game's sync can succeed. */
int acv_jqn_outstanding(void)
{
    if (__atomic_load_n(&s_mode, __ATOMIC_ACQUIRE) <= 0) return 0;
    const int n = __atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE);
    if (n == 0) {
        __atomic_store_n(&s_flush_armed, 1, __ATOMIC_RELEASE);
        const unsigned run = __atomic_exchange_n(&s_since_drain, 0, __ATOMIC_RELAXED);
        unsigned prev = __atomic_load_n(&s_max_since_drain, __ATOMIC_RELAXED);
        while (run > prev && !__atomic_compare_exchange_n(&s_max_since_drain, &prev, run, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    } else if (n <= (s_depth >> 1)) {
        __atomic_store_n(&s_flush_armed, 1, __ATOMIC_RELEASE);
    }
    return n;
}

/* ACV_JQ_NATIVE_STATS: say so when jobs are outstanding and none has finished for 2 s. */
static void jqn_watchdog_main(void)
{
    unsigned long long last = 0; int quiet = 0, said = 0;
    for (;;) {
        jqn_sleep_ms(500u);
        const unsigned long long done = __atomic_load_n(&s_done, __ATOMIC_RELAXED);
        const int out = __atomic_load_n(&s_outstanding, __ATOMIC_RELAXED);
        if (done != last || out == 0) { last = done; quiet = 0; said = 0; continue; }
        if (++quiet >= 4 && !said) {
            said = 1;
            jqn_mutex_lock(&s_mu);
            fprintf(stderr, "[acv-jqn] STALL: %d outstanding, queued %u, running %u (window %d), "
                    "%u pushed since the last drained sync (max before %u), full answers %llu, done %llu\n",
                    out, s_head - s_tail, s_tail - s_base, s_window,
                    __atomic_load_n(&s_since_drain, __ATOMIC_RELAXED), s_max_since_drain,
                    __atomic_load_n(&s_full, __ATOMIC_RELAXED), done);
            { extern uint8_t* vm_base; extern uint32_t g_gcm_park_ea;
              char hold_buf[JQN_MAX_THREADS + 1];
              int hn = s_mode < JQN_MAX_THREADS ? s_mode : JQN_MAX_THREADS;
              if (hn < 0) hn = 0;
              for (int hi = 0; hi < hn; hi++) hold_buf[hi] = s_w[hi].holding ? '1' : '0';
              hold_buf[hn] = '\0';
              if (!s_is_acvd && vm_base) {
                  const uint8_t* r = vm_base + 0x020F0E80u;   /* ACV BLUS30516 Edge ring record */
                  const uint32_t lbl_val = jqn_be32(vm_base + VM_HLE_INJECT_BASE + 0x860u);
                  fprintf(stderr, "[acv-jqn]  RSX parked at %08X; ring %08X..%08X write %08X label %08X cached %08X; "
                          "ring turn %u, lock %d, holding %s\n",
                          __atomic_load_n(&g_gcm_park_ea, __ATOMIC_ACQUIRE), jqn_be32(r), jqn_be32(r + 8), jqn_be32(r + 12),
                          lbl_val, jqn_be32(r + 0x18), __atomic_load_n(&s_alloc_next, __ATOMIC_ACQUIRE),
                          __atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE), hold_buf);
              } else {
                  fprintf(stderr, "[acv-jqn]  RSX parked at %08X; ring turn %u, lock %d, holding %s\n",
                          __atomic_load_n(&g_gcm_park_ea, __ATOMIC_ACQUIRE),
                          __atomic_load_n(&s_alloc_next, __ATOMIC_ACQUIRE),
                          __atomic_load_n(&s_alloc_lock, __ATOMIC_ACQUIRE), hold_buf);
              } }
            for (int t = 0; t < s_mode && t < JQN_MAX_THREADS; t++) {
                const spu_context* c = __atomic_load_n(&s_w[t].ctx, __ATOMIC_ACQUIRE);
                if (!c) continue;
                fprintf(stderr, "[acv-jqn]  thread %d seq %u (oldest unfinished %u) call site 0x%05X hole %08X pc %05X r13 %08X r7 %08X r19 %08X\n",
                        t, s_w[t].cur_seq, s_base, c->gpr[0]._u32[0] & 0x3FFFFu, s_w[t].cur_hole, c->pc & 0x3FFFFu,
                        c->gpr[13]._u32[0], c->gpr[7]._u32[0], c->gpr[19]._u32[0]);
            }
            jqn_mutex_unlock(&s_mu);
        }
    }
}

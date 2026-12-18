/* Unit test for mfc_put_copy() in ps3recomp/runtime/spu/spu_dma.h:
 *   1. Exact byte copy and zero overrun across sizes 0..512 and all alignments.
 *   2. Concurrent 128B & 256B RSX JTS hole patching stress test verifying that
 *      a spinning FIFO reader polling word 0 never observes stale bytes in
 *      words 1..N-1 once word 0 changes. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <pthread.h>
#endif

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wsign-compare"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "spu_dma.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* Minimal stub symbols referenced by unused inline paths in spu_dma.h */
uint8_t* vm_base = NULL;
volatile uint32_t g_spu_coh_any_reserved = 0;
unsigned char g_spu_coh_bitmap[1] = {0};
void spu_coh_notify_write(uint32_t ea) { (void)ea; }
void spu_coh_notify_write_except(uint32_t ea, const void* self) { (void)ea; (void)self; }
void spu_lockline_lock_ea(uint32_t ea, uint32_t size) { (void)ea; (void)size; }
void spu_lockline_unlock_ea(uint32_t ea, uint32_t size) { (void)ea; (void)size; }
int spu_coh_is_reserved(uint32_t ea) { (void)ea; return 0; }
int mfc_ea_range_committed_slow(uint32_t ea, uint32_t size) { (void)ea; (void)size; return 1; }
uint32_t g_spu_ea_commit_bits[1] = {0};

#if defined(_MSC_VER) && !defined(__clang__)
#define TEST_ALIGN(N) __declspec(align(N))
#else
#define TEST_ALIGN(N) __attribute__((aligned(N)))
#endif

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_sizes_and_alignments(void)
{
    static const uint32_t sizes[] = {
        0u, 1u, 2u, 3u, 4u, 5u, 7u, 8u, 11u, 12u, 15u, 16u,
        17u, 20u, 24u, 31u, 32u, 48u, 64u, 96u, 128u, 144u,
        192u, 256u, 260u, 272u, 384u, 512u
    };
    uint8_t src_buf[600];
    uint8_t dst_buf[600];

    for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
        const uint32_t sz = sizes[si];
        for (uint32_t da = 0; da < 16u; da++) {
            for (uint32_t sa = 0; sa < 16u; sa += 3u) {
                memset(dst_buf, 0xA5, sizeof(dst_buf));
                for (uint32_t i = 0; i < sz; i++)
                    src_buf[sa + i] = (uint8_t)((i * 73u + sz * 13u + da * 5u + 1u) & 0xFFu);

                mfc_put_copy(dst_buf + 16u + da, src_buf + sa, sz);

                /* Verify leading and trailing guard bytes untouched */
                for (uint32_t i = 0; i < 16u + da; i++)
                    CHECK(dst_buf[i] == 0xA5u);
                for (uint32_t i = 0; i < sz; i++)
                    CHECK(dst_buf[16u + da + i] == src_buf[sa + i]);
                for (uint32_t i = 16u + da + sz; i < sizeof(dst_buf); i++)
                    CHECK(dst_buf[i] == 0xA5u);
            }
        }
    }
}

typedef struct {
    TEST_ALIGN(128) uint8_t hole[256];
    uint32_t hole_bytes;
    uint32_t iters;
    volatile uint32_t reader_ack;
    volatile uint32_t torn_errors;
} jts_stress_t;

static inline uint32_t load_u32_acq(const uint8_t* p)
{
#if defined(_MSC_VER) && !defined(__clang__)
    uint32_t v = *(const volatile uint32_t*)p;
    _ReadWriteBarrier();
    return v;
#else
    return __atomic_load_n((const uint32_t*)p, __ATOMIC_ACQUIRE);
#endif
}

static inline void store_u32_rel(volatile uint32_t* p, uint32_t v)
{
#if defined(_MSC_VER) && !defined(__clang__)
    _ReadWriteBarrier();
    *p = v;
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

static void run_reader(jts_stress_t* st)
{
    const uint32_t nwords = st->hole_bytes / 4u;
    for (uint32_t iter = 1u; iter <= st->iters; iter++) {
        const uint32_t expect_w0 = 0x20000000u | iter;
        while (load_u32_acq(st->hole) != expect_w0) {
            /* Spin like RSX FIFO jump-park loop */
        }
        /* Acquire fence matching cellGcmSys.c jump-park exit */
#if defined(_MSC_VER) && !defined(__clang__)
        _ReadWriteBarrier();
#else
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
        for (uint32_t w = 1u; w < nwords; w++) {
            uint32_t got;
            memcpy(&got, st->hole + w * 4u, 4u);
            const uint32_t want = (iter << 16) ^ (w * 0x9E3779B1u);
            if (got != want) {
                st->torn_errors++;
                break;
            }
        }
        store_u32_rel(&st->reader_ack, iter);
    }
}

#ifdef _WIN32
static DWORD WINAPI reader_thread_entry(LPVOID arg)
{
    run_reader((jts_stress_t*)arg);
    return 0;
}
#else
static void* reader_thread_entry(void* arg)
{
    run_reader((jts_stress_t*)arg);
    return NULL;
}
#endif

static void test_concurrent_jts_hole(uint32_t hole_bytes, uint32_t iters)
{
    jts_stress_t st;
    memset(&st, 0, sizeof(st));
    st.hole_bytes = hole_bytes;
    st.iters = iters;
    const uint32_t nwords = hole_bytes / 4u;

#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 0, reader_thread_entry, &st, 0, NULL);
    CHECK(th != NULL);
#else
    pthread_t th;
    CHECK(pthread_create(&th, NULL, reader_thread_entry, &st) == 0);
#endif

    TEST_ALIGN(16) uint8_t src[256];
    for (uint32_t iter = 1u; iter <= iters; iter++) {
        /* Poison trailing hole words with stale sentinel, then park word 0
         * with a JUMP-to-self before patching the entire hole via mfc_put_copy. */
        memset(st.hole + 4u, 0xDE, hole_bytes - 4u);
        const uint32_t jts = 0x20000000u; /* JTS word (never equals 0x20000000 | iter) */
        mfc_put_release_u32(st.hole, jts);

        const uint32_t w0 = 0x20000000u | iter;
        memcpy(src, &w0, 4u);
        for (uint32_t w = 1u; w < nwords; w++) {
            const uint32_t val = (iter << 16) ^ (w * 0x9E3779B1u);
            memcpy(src + w * 4u, &val, 4u);
        }

        mfc_put_copy(st.hole, src, hole_bytes);

        while (load_u32_acq((const uint8_t*)&st.reader_ack) != iter) {
        }
    }

#ifdef _WIN32
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif

    CHECK(st.torn_errors == 0u);
}

int main(void)
{
    test_sizes_and_alignments();
    test_concurrent_jts_hole(128u, 50000u);
    test_concurrent_jts_hole(256u, 50000u);
    printf("ALL MFC_PUT_COPY TESTS PASSED!\n");
    return 0;
}

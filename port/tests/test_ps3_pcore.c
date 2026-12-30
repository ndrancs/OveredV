/* Unit test for ps3_select_pcore_cpusets() in ps3recomp/include/ps3emu/ps3_pcore.h. */
#include "ps3emu/ps3_pcore.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

int main(void)
{
    uint32_t out[64];

    /* 1. Homogeneous 16-thread CPU (e.g. Ryzen 7): all EfficiencyClass == 0 -> untouched (0) */
    {
        ps3_cpuset_desc d[16];
        for (unsigned i = 0; i < 16; i++) {
            d[i].id = 256u + i;
            d[i].efficiency_class = 0u;
            d[i].parked = 0u;
        }
        CHECK(ps3_select_pcore_cpusets(d, 16, out, 64) == 0u);
    }

    /* 2. Intel i7-12700K (8P/16T eff=1 + 4E/4T eff=0): selects all 16 P-core threads */
    {
        ps3_cpuset_desc d[20];
        for (unsigned i = 0; i < 16; i++) {
            d[i].id = 0x100u + i;
            d[i].efficiency_class = 1u;
            d[i].parked = 0u;
        }
        for (unsigned i = 16; i < 20; i++) {
            d[i].id = 0x100u + i;
            d[i].efficiency_class = 0u;
            d[i].parked = 0u;
        }
        unsigned n = ps3_select_pcore_cpusets(d, 20, out, 64);
        CHECK(n == 16u);
        for (unsigned i = 0; i < 16; i++) CHECK(out[i] == 0x100u + i);
    }

    /* 3. 3-tier hybrid (P=2, E=1, LP-E=0) with 2 parked P-threads: selects unparked P-threads only */
    {
        ps3_cpuset_desc d[14] = {
            { 10, 2, 0, 0 }, { 11, 2, 0, 0 }, { 12, 2, 1, 0 }, { 13, 2, 1, 0 },
            { 14, 2, 0, 0 }, { 15, 2, 0, 0 }, { 16, 2, 0, 0 }, { 17, 2, 0, 0 },
            { 20, 1, 0, 0 }, { 21, 1, 0, 0 }, { 22, 1, 0, 0 }, { 23, 1, 0, 0 },
            { 30, 0, 0, 0 }, { 31, 0, 0, 0 },
        };
        unsigned n = ps3_select_pcore_cpusets(d, 14, out, 64);
        CHECK(n == 6u);
        CHECK(out[0] == 10 && out[1] == 11 && out[2] == 14 &&
              out[3] == 15 && out[4] == 16 && out[5] == 17);
    }

    /* 4. Small hybrid (only 2 P-core threads + 8 E-core threads): returns 0 (< 4 P-core guard) */
    {
        ps3_cpuset_desc d[10];
        d[0] = (ps3_cpuset_desc){ 1, 1, 0, 0 };
        d[1] = (ps3_cpuset_desc){ 2, 1, 0, 0 };
        for (unsigned i = 2; i < 10; i++)
            d[i] = (ps3_cpuset_desc){ 10u + i, 0, 0, 0 };
        CHECK(ps3_select_pcore_cpusets(d, 10, out, 64) == 0u);
    }

    /* 5. Capacity overflow & NULL safety */
    {
        ps3_cpuset_desc d[8] = {
            { 1, 1, 0, 0 }, { 2, 1, 0, 0 }, { 3, 1, 0, 0 }, { 4, 1, 0, 0 },
            { 5, 0, 0, 0 }, { 6, 0, 0, 0 }, { 7, 0, 0, 0 }, { 8, 0, 0, 0 },
        };
        CHECK(ps3_select_pcore_cpusets(d, 8, out, 3) == 0u);
        CHECK(ps3_select_pcore_cpusets(NULL, 8, out, 8) == 0u);
        CHECK(ps3_select_pcore_cpusets(d, 0, out, 8) == 0u);
    }

    /* 6. Windows 10 + Intel i7-12700K fallback (#14): EfficiencyClass == 0 on all
     *    20 threads, but 8 SMT P-cores (smt_siblings == 2, 16 threads) + 4 non-SMT
     *    E-cores (smt_siblings == 1, 4 threads) -> selects all 16 P-core threads. */
    {
        ps3_cpuset_desc d[20];
        for (unsigned i = 0; i < 16; i++)
            d[i] = (ps3_cpuset_desc){ 0x200u + i, 0u, 0u, 2u };
        for (unsigned i = 16; i < 20; i++)
            d[i] = (ps3_cpuset_desc){ 0x200u + i, 0u, 0u, 1u };
        unsigned n = ps3_select_pcore_cpusets(d, 20, out, 64);
        CHECK(n == 16u);
        for (unsigned i = 0; i < 16; i++) CHECK(out[i] == 0x200u + i);
    }

    /* 7. Windows 10 homogeneous SMT CPU (e.g. Ryzen 7 8C/16T: eff == 0, all
     *    smt_siblings == 2) -> untouched (0). */
    {
        ps3_cpuset_desc d[16];
        uint8_t llcs[16];
        unsigned n_llcs = 99u;
        for (unsigned i = 0; i < 16; i++) {
            d[i] = (ps3_cpuset_desc){ 0x300u + i, 0u, 0u, 2u };
            llcs[i] = 0u;
        }
        CHECK(ps3_select_pcore_cpusets(d, 16, out, 64) == 0u);
        CHECK(ps3_select_llc_cpusets(d, llcs, 16, 1u, &n_llcs, out, 64) == 0u);
        CHECK(n_llcs == 1u);
    }

    /* 8. AMD Ryzen 9 3900X topology (#76: 12C/24T across 4 Zen 2 CCX L3 caches,
     *    6 threads per LastLevelCacheIndex group: 0, 6, 12, 18):
     *    - PS3_WIN_LLC_GROUPS=0 (default): reports 4 LLCs, returns 0 (untouched).
     *    - PS3_WIN_LLC_GROUPS=1: selects 6 threads of CCX 0 (0x400..0x405).
     *    - PS3_WIN_LLC_GROUPS=2: selects 12 threads of CCD 0 (0x400..0x40B).
     *    - PS3_WIN_LLC_GROUPS=4: >= total LLC count -> returns 0 (all cores). */
    {
        ps3_cpuset_desc d[24];
        uint8_t llcs[24];
        for (unsigned i = 0; i < 24; i++) {
            d[i] = (ps3_cpuset_desc){ 0x400u + i, 0u, 0u, 2u };
            llcs[i] = (uint8_t)((i / 6u) * 6u); /* 0, 6, 12, 18 */
        }
        unsigned n_llcs = 0u;
        CHECK(ps3_select_llc_cpusets(d, llcs, 24, 0u, &n_llcs, out, 64) == 0u);
        CHECK(n_llcs == 4u);

        unsigned n1 = ps3_select_llc_cpusets(d, llcs, 24, 1u, &n_llcs, out, 64);
        CHECK(n1 == 6u && n_llcs == 4u);
        for (unsigned i = 0; i < 6; i++) CHECK(out[i] == 0x400u + i);

        unsigned n2 = ps3_select_llc_cpusets(d, llcs, 24, 2u, &n_llcs, out, 64);
        CHECK(n2 == 12u && n_llcs == 4u);
        for (unsigned i = 0; i < 12; i++) CHECK(out[i] == 0x400u + i);

        CHECK(ps3_select_llc_cpusets(d, llcs, 24, 4u, &n_llcs, out, 64) == 0u);
        CHECK(n_llcs == 4u);
    }

    printf("ALL PS3_PCORE TESTS PASSED!\n");
    return 0;
}

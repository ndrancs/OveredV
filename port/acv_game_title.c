/* acv_game_title.c: host-side title_fn lookup + tiny OS helpers for freestanding
 * overedv_game.so / overedv_game.dll (keeps ps3recomp's PS3_GAME_ABI=4 unchanged). */
#ifdef PS3_GAME_SPLIT
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sched.h>
#include <time.h>
#endif

#include "acv_game_calls.h"

void acv_host_yield(void)
{
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

uint64_t acv_host_mono_ms(void)
{
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

void* acv_host_malloc(size_t sz)
{
    return malloc(sz);
}

/* Runtime symbols provided by host (acv_host_yield / acv_host_mono_ms / acv_host_malloc are defined above). */
extern void spu_overlay_register_region_at(void);
extern void spu_overlay_register_sig_region_at(void);
extern void spu_coh_is_reserved(void);
extern void spu_wrch_word(void);
extern void spu_wrch_xfer_wait(void);
extern void spu_llar_noop_commit(void);
extern void spu_interp_run_until(void);
extern void spu_indirect_branch_mt(void);
extern void spu_call_invoke(void);
extern void spu_depth_sample(void);
extern void acv_jqn_submit(void);       /* acv_jq_native.c */
extern void acv_jqn_outstanding(void);
extern void acv_jqn_rsx_parked(void);
extern void acv_jqn_alloc_gate(void);
extern void acv_jqn_alloc_done(void);
extern void acv_jqn_wait_space(void);
extern void acv_jqn_wait_drained(void);
extern void acv_jqn_ext_push(void);
extern void acv_jqn_ext_job_end(void);

void* ps3_game_title_fn(const char* name)
{
    if (!name) return 0;
#define ACV_GT_FIND_(n) if (strcmp(name, #n) == 0) return (void*)&n;
    ACV_GAME_TITLE_FUNCS(ACV_GT_FIND_)
#undef ACV_GT_FIND_
    return 0;
}
#endif /* PS3_GAME_SPLIT */

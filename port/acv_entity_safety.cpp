#include "acv_entity_safety.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#if defined(_MSC_VER) && !defined(__clang__)
#  include <intrin.h>
#endif

#ifndef ACV_ENTITY_SAFETY_UNIT_TEST
#  include "ps3emu/ppu_lift.h"
#  include "acv_game_calls.h"
#  ifdef PS3_GAME_SPLIT
#    include "titles/acvd/acvd_game_calls.h"
#  endif
extern "C" {
extern uint8_t* vm_base;
extern uint32_t g_sys_mem_bump_ptr;
#ifndef PS3_GAME_SPLIT
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}
#endif

namespace acv {

namespace {

std::atomic<uint32_t> s_static_heap_start_ea{0u};
std::atomic<uint32_t> s_static_heap_end_ea{0u};

inline uint16_t bswap16(uint16_t v)
{
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    return v;
#else
    return static_cast<uint16_t>((v >> 8) | (v << 8));
#endif
}

inline uint32_t bswap32(uint32_t v)
{
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    return v;
#else
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
#endif
}

inline bool range_in_mem(const GuestMemView& mem, uint32_t ea, uint32_t size)
{
    if (!mem.base || ea == 0u || size == 0u) return false;
    const uint64_t end = static_cast<uint64_t>(ea) + static_cast<uint64_t>(size);
    if (end > 0x100000000ull) return false;
    if (mem.main_end > mem.main_start && ea >= mem.main_start && end <= mem.main_end) {
        return true;
    }
    if (mem.heap_end > mem.heap_start && ea >= mem.heap_start && end <= mem.heap_end) {
        return true;
    }
    if (mem.static_heap_end > mem.static_heap_start &&
        ea >= mem.static_heap_start && end <= mem.static_heap_end) {
        return true;
    }
    return false;
}

inline bool valid_aligned_ptr(const GuestMemView& mem, uint32_t ea, uint32_t size)
{
    return (ea & 3u) == 0u && range_in_mem(mem, ea, size);
}

/* RayCastResult (0x530 bytes) may reside in heap/main/static_heap OR on a
 * PPU worker thread's guest stack ([0xD0000000, 0xE0000000)). */
inline bool valid_aligned_ptr_or_ppu_stack(const GuestMemView& mem, uint32_t ea, uint32_t size)
{
    if ((ea & 3u) != 0u || !mem.base || ea == 0u || size == 0u) return false;
    if (range_in_mem(mem, ea, size)) return true;
    const uint64_t end = static_cast<uint64_t>(ea) + static_cast<uint64_t>(size);
    return ea >= 0xD0000000u && end <= 0xE0000000ull;
}

inline uint32_t rd_be32(const uint8_t* base, uint32_t ea)
{
    uint32_t raw = 0u;
    std::memcpy(&raw, base + ea, sizeof(raw));
    return bswap32(raw);
}

inline void wr_be32(uint8_t* base, uint32_t ea, uint32_t val)
{
    const uint32_t raw = bswap32(val);
    std::memcpy(base + ea, &raw, sizeof(raw));
}

inline bool entity_vtable_is_dead_or_invalid(const GuestMemView& mem,
                                             uint32_t entity_va,
                                             const DamageObjLayout& layout)
{
    const uint32_t min_entity_size = layout.entity_refcount_off + (layout.refcount_is_u32 ? 4u : 2u);
    if (!valid_aligned_ptr(mem, entity_va, min_entity_size)) {
        return true;
    }
    const uint32_t vt = rd_be32(mem.base, entity_va);
    if (vt == layout.cmfc_object_vt) {
        return true;
    }
    /* A live Entity vtable always resides in .rodata inside the main image window. */
    if ((vt & 3u) != 0u || vt < mem.main_start || static_cast<uint64_t>(vt) + 0x38ull > mem.main_end) {
        return true;
    }
    return false;
}

} // namespace

void entity_safety_set_static_heap_range(uint32_t start_ea, uint32_t end_ea)
{
    if (end_ea > start_ea) {
        s_static_heap_start_ea.store(start_ea, std::memory_order_relaxed);
        s_static_heap_end_ea.store(end_ea, std::memory_order_release);
    } else {
        s_static_heap_end_ea.store(0u, std::memory_order_release);
        s_static_heap_start_ea.store(0u, std::memory_order_relaxed);
    }
}

int16_t entity_atomic_be16_fetch_add(uint8_t* ptr, int16_t delta)
{
#if defined(_MSC_VER) && !defined(__clang__)
    auto* vslot = reinterpret_cast<volatile short*>(ptr);
    short old_raw_s = *vslot;
    for (;;) {
        const uint16_t old_raw   = static_cast<uint16_t>(old_raw_s);
        const uint16_t old_host  = bswap16(old_raw);
        const uint16_t new_host  = static_cast<uint16_t>(old_host + static_cast<uint16_t>(delta));
        const short    new_raw_s = static_cast<short>(bswap16(new_host));
        const short    prev_s    = _InterlockedCompareExchange16(vslot, new_raw_s, old_raw_s);
        if (prev_s == old_raw_s) {
            return static_cast<int16_t>(old_host);
        }
        old_raw_s = prev_s;
    }
#else
    auto* slot = reinterpret_cast<uint16_t*>(ptr);
    uint16_t old_raw = __atomic_load_n(slot, __ATOMIC_RELAXED);
    for (;;) {
        const uint16_t old_host = bswap16(old_raw);
        const uint16_t new_host = static_cast<uint16_t>(old_host + static_cast<uint16_t>(delta));
        const uint16_t new_raw  = bswap16(new_host);
        if (__atomic_compare_exchange_n(slot, &old_raw, new_raw, true,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return static_cast<int16_t>(old_host);
        }
    }
#endif
}

int32_t entity_atomic_be32_fetch_add(uint8_t* ptr, int32_t delta)
{
#if defined(_MSC_VER) && !defined(__clang__)
    auto* vslot = reinterpret_cast<volatile long*>(ptr);
    long old_raw_l = *vslot;
    for (;;) {
        const uint32_t old_raw   = static_cast<uint32_t>(old_raw_l);
        const uint32_t old_host  = bswap32(old_raw);
        const uint32_t new_host  = static_cast<uint32_t>(old_host + static_cast<uint32_t>(delta));
        const long     new_raw_l = static_cast<long>(bswap32(new_host));
        const long     prev_l    = _InterlockedCompareExchange(vslot, new_raw_l, old_raw_l);
        if (prev_l == old_raw_l) {
            return static_cast<int32_t>(old_host);
        }
        old_raw_l = prev_l;
    }
#else
    auto* slot = reinterpret_cast<uint32_t*>(ptr);
    uint32_t old_raw = __atomic_load_n(slot, __ATOMIC_RELAXED);
    for (;;) {
        const uint32_t old_host = bswap32(old_raw);
        const uint32_t new_host = static_cast<uint32_t>(old_host + static_cast<uint32_t>(delta));
        const uint32_t new_raw  = bswap32(new_host);
        if (__atomic_compare_exchange_n(slot, &old_raw, new_raw, true,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return static_cast<int32_t>(old_host);
        }
    }
#endif
}

DamageObjSanitizeResult sanitize_damage_obj_pre(const GuestMemView& mem,
                                                uint32_t obj_va,
                                                const DamageObjLayout& layout,
                                                uint32_t* out_prev_owner_ref)
{
    DamageObjSanitizeResult res{};
    if (out_prev_owner_ref) *out_prev_owner_ref = 0u;

    const uint32_t min_dmg_size = layout.owner_ref_off + 4u;
    if (!valid_aligned_ptr(mem, obj_va, min_dmg_size)) {
        return res;
    }

    uint32_t owner_ref   = rd_be32(mem.base, obj_va + layout.owner_ref_off);
    const uint32_t owner_ptr = rd_be32(mem.base, obj_va + layout.owner_ptr_off);
    uint32_t raw_shooter = rd_be32(mem.base, obj_va + layout.raw_shooter_off);
    const uint32_t hit_ref = rd_be32(mem.base, obj_va + layout.hit_ref_off);

    if (owner_ref != 0u) {
        if (entity_vtable_is_dead_or_invalid(mem, owner_ref, layout)) {
            wr_be32(mem.base, obj_va + layout.owner_ptr_off, 0u);
            wr_be32(mem.base, obj_va + layout.owner_ref_off, 0u);
            if (raw_shooter == owner_ref) {
                wr_be32(mem.base, obj_va + layout.raw_shooter_off, 0u);
                raw_shooter = 0u;
            }
            owner_ref = 0u;
            res.cleared_destroyed_owner_ref = true;
        } else if (owner_ptr == 0u &&
                   entity_is_dead_byte(mem.base[owner_ref + layout.entity_state_off])) {
            /* DamageObj::Update (ACV 0x00C89B60 / ACVD 0x00C94E34) skips the IsDead() +
             * Release() block whenever owner_ptr == NULL. Release atomically here so an
             * orphaned dead owner ref cannot linger or propagate to child DamageObjs. */
            if (layout.refcount_is_u32) {
                entity_atomic_be32_fetch_add(mem.base + owner_ref + layout.entity_refcount_off, -1);
            } else {
                entity_atomic_be16_fetch_add(mem.base + owner_ref + layout.entity_refcount_off, -1);
            }
            wr_be32(mem.base, obj_va + layout.owner_ref_off, 0u);
            if (raw_shooter == owner_ref) {
                wr_be32(mem.base, obj_va + layout.raw_shooter_off, 0u);
                raw_shooter = 0u;
            }
            owner_ref = 0u;
            res.released_orphan_dead_owner = true;
        }
    }

    if (raw_shooter != 0u && entity_vtable_is_dead_or_invalid(mem, raw_shooter, layout)) {
        wr_be32(mem.base, obj_va + layout.raw_shooter_off, 0u);
        res.cleared_destroyed_raw_shooter = true;
    }

    if (hit_ref != 0u && entity_vtable_is_dead_or_invalid(mem, hit_ref, layout)) {
        wr_be32(mem.base, obj_va + layout.hit_ref_off, 0u);
        res.cleared_destroyed_hit_ref = true;
    }

    if (out_prev_owner_ref) *out_prev_owner_ref = owner_ref;
    return res;
}

bool sanitize_damage_obj_post(const GuestMemView& mem,
                              uint32_t obj_va,
                              const DamageObjLayout& layout,
                              uint32_t prev_owner_ref)
{
    if (prev_owner_ref == 0u) return false;
    const uint32_t min_dmg_size = layout.owner_ref_off + 4u;
    if (!valid_aligned_ptr(mem, obj_va, min_dmg_size)) return false;

    const uint32_t post_owner_ref = rd_be32(mem.base, obj_va + layout.owner_ref_off);
    if (post_owner_ref != 0u) return false;

    const uint32_t raw_shooter = rd_be32(mem.base, obj_va + layout.raw_shooter_off);
    if (raw_shooter != prev_owner_ref) return false;

    wr_be32(mem.base, obj_va + layout.raw_shooter_off, 0u);
    return true;
}

bool cmfc_singleton_dtor_target_valid(uint32_t this_va,
                                      uint32_t singleton_ptr_val,
                                      uint32_t expected_bss_va)
{
    if (this_va == 0u) return false;
    if (singleton_ptr_val != 0u && this_va == singleton_ptr_val) return true;
    if (expected_bss_va != 0u && this_va == expected_bss_va) return true;
    return false;
}

bool world_raycast_pair_mgr_has_inflight_old_slice(const GuestMemView& mem,
                                                   uint32_t mgr_va)
{
    constexpr uint32_t kPairStride = 0x58u;
    if (!valid_aligned_ptr(mem, mgr_va, 0x168u)) return false;
    /* Embedded RayCastChunkTask at mgr + 0x74 stores its owner pointer at
     * task + 0xE4 == mgr + 0x158. Verify self-pointer before reading fields. */
    if (rd_be32(mem.base, mgr_va + 0x158u) != mgr_va) return false;
    if (rd_be32(mem.base, mgr_va + 0x160u) != 0u) return true;

    const uint32_t active_idx    = rd_be32(mem.base, mgr_va + 0x28u);
    const uint32_t old_slice_off = (active_idx == 0u) ? 0x20u : 0x18u;
    const uint32_t old_start     = rd_be32(mem.base, mgr_va + old_slice_off);
    const uint32_t old_count     = rd_be32(mem.base, mgr_va + old_slice_off + 4u);
    if (old_count == 0u) return false;

    const uint32_t pairs_base = rd_be32(mem.base, mgr_va + 0x0Cu);
    const uint32_t capacity   = rd_be32(mem.base, mgr_va + 0x10u);
    if (capacity == 0u || capacity > 65536u || old_start >= capacity || old_count > capacity) {
        return false;
    }
    if (!valid_aligned_ptr(mem, pairs_base, capacity * kPairStride)) {
        return false;
    }

    uint32_t idx = old_start;
    for (uint32_t i = 0u; i < old_count; ++i) {
        const uint32_t pair_va = pairs_base + idx * kPairStride;
        if (rd_be32(mem.base, pair_va + 0x24u) != 0u) {
            return true;
        }
        ++idx;
        if (idx >= capacity) idx -= capacity;
    }
    return false;
}

WorldRayCastCallbackCheck sanitize_world_raycast_pair_callback(const GuestMemView& mem,
                                                               uint32_t pair_va,
                                                               uint32_t result_va)
{
    WorldRayCastCallbackCheck chk{};
    if (!valid_aligned_ptr(mem, pair_va, 0x58u)) {
        chk.invalid_pair_ptr = true;
        return chk;
    }

    const uint32_t rtype = rd_be32(mem.base, pair_va + 0x50u);
    chk.raycast_type = rtype;
    if (rtype == 0u || rtype > 6u) {
        /* Retire in-flight raycast handle (+0x24). When rtype == 0, Clear()
         * already reset bit 31 of +0x54 for the recycled slot; when rtype > 6,
         * mark bit 31 resolved so no caller spins waiting on completion. */
        wr_be32(mem.base, pair_va + 0x24u, 0u);
        if (rtype > 6u) {
            const uint32_t flags = rd_be32(mem.base, pair_va + 0x54u);
            wr_be32(mem.base, pair_va + 0x54u, flags | 0x80000000u);
        }
        chk.cleared_or_invalid_type = true;
        return chk;
    }

    if (!valid_aligned_ptr_or_ppu_stack(mem, result_va, 0x530u)) {
        wr_be32(mem.base, pair_va + 0x24u, 0u);
        const uint32_t flags = rd_be32(mem.base, pair_va + 0x54u);
        wr_be32(mem.base, pair_va + 0x54u, flags | 0x80000000u);
        chk.invalid_result_ptr = true;
        return chk;
    }

    chk.allow_dispatch = true;
    return chk;
}

#ifndef ACV_ENTITY_SAFETY_UNIT_TEST

namespace {

/* Verified BLUS30516 v01.03 addresses (Armored Core V):
 *  - 0x00C8C038 / 0x00C8C048: Entity::AddRef / Entity::Release (10/11 Entity vtables)
 *  - 0x00CBB9BC / 0x00CBB998: MiniEntity::AddRef / MiniEntity::Release (direct-call 00C8C038/48)
 *  - 0x010A3098 / 0x010A3048: CMfcObject DLRuntimeClass singleton complete/deleting dtors
 *    (sit immediately at vt_CMfcObject 0x01B7AAD0 + 0x18 / + 0x1C in .rodata;
 *     singleton ptr lives at 0x020EBDD0 -> 4-byte-aligned static BSS 0x020EBDD8). */
constexpr uint32_t kAcvEntityAddRef        = 0x00C8C038u;
constexpr uint32_t kAcvEntityRelease       = 0x00C8C048u;
constexpr uint32_t kAcvMiniEntityAddRef    = 0x00CBB9BCu;
constexpr uint32_t kAcvMiniEntityRelease   = 0x00CBB998u;
constexpr uint32_t kAcvCmfcMgrDtor         = 0x010A3098u;
constexpr uint32_t kAcvCmfcMgrDelDtor      = 0x010A3048u;
constexpr uint32_t kAcvCmfcMgrSingletonPtr = 0x020EBDD0u;
constexpr uint32_t kAcvCmfcMgrSingletonBss = 0x020EBDD8u;
constexpr uint32_t kAcvRayCastMgrFlipNop   = 0x00D17F64u;
constexpr uint32_t kAcvRayCastMgrFlipBody  = 0x00D17F68u;
constexpr uint32_t kAcvRayCastPairDone     = 0x00D1A8A8u;
constexpr uint32_t kAcvRayCastTaskExec     = 0x00D1AF14u;

#ifdef PS3_GAME_SPLIT
/* Verified BLUS31194 v01.02 addresses (Armored Core: Verdict Day):
 *  - Entity::AddRef (0x00C97E0C) / Release (0x00C97DE0) are already 32-bit atomic in ACVD.
 *  - 0x011BB5C0 / 0x011BB57C: CMfcObject DLRuntimeClass singleton complete/deleting dtors
 *    (sit immediately at vt_CMfcObject 0x01CF6ED8 + 0x18 / + 0x1C in .rodata;
 *     singleton ptr lives at 0x021C9CA8 -> 4-byte-aligned static BSS 0x021C9CB0). */
constexpr uint32_t kAcvdCmfcMgrDtor         = 0x011BB5C0u;
constexpr uint32_t kAcvdCmfcMgrDelDtor      = 0x011BB57Cu;
constexpr uint32_t kAcvdCmfcMgrSingletonPtr = 0x021C9CA8u;
constexpr uint32_t kAcvdCmfcMgrSingletonBss = 0x021C9CB0u;
constexpr uint32_t kAcvdRayCastMgrFlipNop   = 0x00D1D37Cu;
constexpr uint32_t kAcvdRayCastMgrFlipBody  = 0x00D1D380u;
constexpr uint32_t kAcvdRayCastPairDoneThk  = 0x00D1FF7Cu;
constexpr uint32_t kAcvdRayCastPairDone     = 0x00D1FF80u;
constexpr uint32_t kAcvdRayCastTaskExec     = 0x00D20584u;
#endif

inline void safety_drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
}

inline GuestMemView live_guest_mem()
{
#if defined(_MSC_VER) && !defined(__clang__)
    const uint32_t bump = *static_cast<const volatile uint32_t*>(&g_sys_mem_bump_ptr);
#else
    const uint32_t bump = __atomic_load_n(&g_sys_mem_bump_ptr, __ATOMIC_RELAXED);
#endif
    const uint32_t heap_end = (bump >= 0x40000000u && bump <= 0x50000000u) ? bump : 0x40000000u;
    const uint32_t sh_end   = s_static_heap_end_ea.load(std::memory_order_acquire);
    const uint32_t sh_start = (sh_end != 0u)
                            ? s_static_heap_start_ea.load(std::memory_order_relaxed)
                            : 0u;
    return GuestMemView{ vm_base, 0x00010000u, 0x10000000u, 0x40000000u, heap_end, sh_start, sh_end };
}

void hook_acv_entity_addref(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const GuestMemView mem = live_guest_mem();
    if (!valid_aligned_ptr(mem, this_va, kAcvDamageObjLayout.entity_refcount_off + 2u)) {
        return;
    }
    const int16_t prev = entity_atomic_be16_fetch_add(
        mem.base + this_va + kAcvDamageObjLayout.entity_refcount_off, 1);
    ctx->gpr[9] = static_cast<uint64_t>(static_cast<uint16_t>(static_cast<uint16_t>(prev) + 1u));
}

void hook_acv_entity_release(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const GuestMemView mem = live_guest_mem();
    if (!valid_aligned_ptr(mem, this_va, kAcvDamageObjLayout.entity_refcount_off + 2u)) {
        return;
    }
    const int16_t prev = entity_atomic_be16_fetch_add(
        mem.base + this_va + kAcvDamageObjLayout.entity_refcount_off, -1);
    ctx->gpr[9] = static_cast<uint64_t>(static_cast<uint16_t>(static_cast<uint16_t>(prev) - 1u));
}

void guard_cmfc_mgr_dtor(ppu_context* ctx,
                         const char* tag,
                         uint32_t singleton_ptr_ea,
                         uint32_t expected_bss_va,
                         void (*orig)(ppu_context*))
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const GuestMemView mem = live_guest_mem();
    const uint32_t cur_singleton =
        valid_aligned_ptr(mem, singleton_ptr_ea, 4u) ? rd_be32(mem.base, singleton_ptr_ea) : 0u;
    if (!cmfc_singleton_dtor_target_valid(this_va, cur_singleton, expected_bss_va)) {
        static std::atomic<uint32_t> s_blocked{0u};
        const uint32_t n = s_blocked.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (n <= 16u || (n & (n - 1u)) == 0u) {
            std::fprintf(stderr,
                "[entity-safety] blocked OOB %s on freed CMfcObject=0x%08X "
                "(expected singleton=0x%08X/0x%08X, lr=0x%08X, count=%u)\n",
                tag, this_va, cur_singleton, expected_bss_va,
                static_cast<uint32_t>(ctx->lr), n);
        }
        return;
    }
    orig(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acv_cmfc_mgr_dtor(ppu_context* ctx)
{
    guard_cmfc_mgr_dtor(ctx, "ACV-CMfcObject+0x18(010A3098)",
                        kAcvCmfcMgrSingletonPtr, kAcvCmfcMgrSingletonBss, func_010A3098);
}

void hook_acv_cmfc_mgr_del_dtor(ppu_context* ctx)
{
    guard_cmfc_mgr_dtor(ctx, "ACV-CMfcObject+0x1C(010A3048)",
                        kAcvCmfcMgrSingletonPtr, kAcvCmfcMgrSingletonBss, func_010A3048);
}

void drain_raycast_pair_mgr_before_flip(uint32_t mgr_va)
{
    if (mgr_va == 0u || !world_raycast_pair_mgr_has_inflight_old_slice(live_guest_mem(), mgr_va)) {
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
    do {
        std::this_thread::yield();
        if (!world_raycast_pair_mgr_has_inflight_old_slice(live_guest_mem(), mgr_va)) {
            return;
        }
    } while (std::chrono::steady_clock::now() < deadline);
}

void guard_raycast_pair_finished(ppu_context* ctx, const char* title, void (*orig)(ppu_context*))
{
    const uint32_t pair_va   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t result_va = static_cast<uint32_t>(ctx->gpr[4]);
    const WorldRayCastCallbackCheck chk =
        sanitize_world_raycast_pair_callback(live_guest_mem(), pair_va, result_va);
    if (!chk.allow_dispatch) {
        static std::atomic<uint32_t> s_suppressed{0u};
        const uint32_t n = s_suppressed.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (n <= 16u || (n & (n - 1u)) == 0u) {
            std::fprintf(stderr,
                "[entity-safety] %s suppressed late/invalid WorldRayCastPair::OnRayCastFinished "
                "(pair=0x%08X result=0x%08X type=%u bad_pair=%d bad_res=%d, lr=0x%08X, count=%u)\n",
                title, pair_va, result_va, chk.raycast_type,
                chk.invalid_pair_ptr ? 1 : 0, chk.invalid_result_ptr ? 1 : 0,
                static_cast<uint32_t>(ctx->lr), n);
        }
        return;
    }
    orig(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acv_raycast_mgr_flip_nop(ppu_context* ctx)
{
    drain_raycast_pair_mgr_before_flip(static_cast<uint32_t>(ctx->gpr[3]));
    func_00D17F64(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acv_raycast_mgr_flip_body(ppu_context* ctx)
{
    drain_raycast_pair_mgr_before_flip(static_cast<uint32_t>(ctx->gpr[3]));
    func_00D17F68(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acv_raycast_task_exec(ppu_context* ctx)
{
    const uint32_t task_va = static_cast<uint32_t>(ctx->gpr[3]);
    const GuestMemView mem = live_guest_mem();
    if (valid_aligned_ptr(mem, task_va, 8u)) {
        drain_raycast_pair_mgr_before_flip(rd_be32(mem.base, task_va + 0x04u));
    }
    func_00D1AF14(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acv_raycast_pair_done(ppu_context* ctx)
{
    guard_raycast_pair_finished(ctx, "ACV", func_00D1A8A8);
}

#ifdef PS3_GAME_SPLIT
void hook_acvd_cmfc_mgr_dtor(ppu_context* ctx)
{
    guard_cmfc_mgr_dtor(ctx, "ACVD-CMfcObject+0x18(011BB5C0)",
                        kAcvdCmfcMgrSingletonPtr, kAcvdCmfcMgrSingletonBss,
                        ACVD_LIFTED_FN(011BB5C0));
}

void hook_acvd_cmfc_mgr_del_dtor(ppu_context* ctx)
{
    guard_cmfc_mgr_dtor(ctx, "ACVD-CMfcObject+0x1C(011BB57C)",
                        kAcvdCmfcMgrSingletonPtr, kAcvdCmfcMgrSingletonBss,
                        ACVD_LIFTED_FN(011BB57C));
}

void hook_acvd_raycast_mgr_flip_nop(ppu_context* ctx)
{
    drain_raycast_pair_mgr_before_flip(static_cast<uint32_t>(ctx->gpr[3]));
    ACVD_LIFTED_FN(00D1D37C)(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acvd_raycast_mgr_flip_body(ppu_context* ctx)
{
    drain_raycast_pair_mgr_before_flip(static_cast<uint32_t>(ctx->gpr[3]));
    ACVD_LIFTED_FN(00D1D380)(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acvd_raycast_task_exec(ppu_context* ctx)
{
    const uint32_t task_va = static_cast<uint32_t>(ctx->gpr[3]);
    const GuestMemView mem = live_guest_mem();
    if (valid_aligned_ptr(mem, task_va, 8u)) {
        drain_raycast_pair_mgr_before_flip(rd_be32(mem.base, task_va + 0x04u));
    }
    ACVD_LIFTED_FN(00D20584)(ctx);
    safety_drain_trampoline(ctx);
}

void hook_acvd_raycast_pair_done(ppu_context* ctx)
{
    guard_raycast_pair_finished(ctx, "ACVD", ACVD_LIFTED_FN(00D1FF80));
}
#endif

void log_damage_sanitize(const char* title, uint32_t obj_va, const DamageObjSanitizeResult& r)
{
    if (!r.any()) return;
    static std::atomic<uint32_t> s_hits{0u};
    const uint32_t n = s_hits.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (n <= 16u || (n & (n - 1u)) == 0u) {
        std::fprintf(stderr,
            "[entity-safety] %s sanitized DamageObj=0x%08X "
            "(dead_owner_ref=%d orphan_dead=%d dead_raw_shooter=%d dead_hit_ref=%d, count=%u)\n",
            title, obj_va,
            r.cleared_destroyed_owner_ref ? 1 : 0,
            r.released_orphan_dead_owner ? 1 : 0,
            r.cleared_destroyed_raw_shooter ? 1 : 0,
            r.cleared_destroyed_hit_ref ? 1 : 0,
            n);
    }
}

} // namespace

void entity_safety_install_hooks()
{
    ppu_register_function(kAcvEntityAddRef,       hook_acv_entity_addref);
    ppu_register_function(kAcvEntityRelease,      hook_acv_entity_release);
    ppu_register_function(kAcvMiniEntityAddRef,   hook_acv_entity_addref);
    ppu_register_function(kAcvMiniEntityRelease,  hook_acv_entity_release);
    ppu_register_function(kAcvCmfcMgrDtor,        hook_acv_cmfc_mgr_dtor);
    ppu_register_function(kAcvCmfcMgrDelDtor,     hook_acv_cmfc_mgr_del_dtor);
    ppu_register_function(kAcvRayCastMgrFlipNop,  hook_acv_raycast_mgr_flip_nop);
    ppu_register_function(kAcvRayCastMgrFlipBody, hook_acv_raycast_mgr_flip_body);
    ppu_register_function(kAcvRayCastTaskExec,    hook_acv_raycast_task_exec);
    ppu_register_function(kAcvRayCastPairDone,    hook_acv_raycast_pair_done);
}

void entity_safety_acv_damage_pre(uint32_t obj_va, uint32_t* out_prev_owner_ref)
{
    const DamageObjSanitizeResult r =
        sanitize_damage_obj_pre(live_guest_mem(), obj_va, kAcvDamageObjLayout, out_prev_owner_ref);
    log_damage_sanitize("ACV", obj_va, r);
}

void entity_safety_acv_damage_post(uint32_t obj_va, uint32_t prev_owner_ref)
{
    sanitize_damage_obj_post(live_guest_mem(), obj_va, kAcvDamageObjLayout, prev_owner_ref);
}

void entity_safety_acvd_install_hooks()
{
#ifdef PS3_GAME_SPLIT
    ppu_register_function(kAcvdCmfcMgrDtor,        hook_acvd_cmfc_mgr_dtor);
    ppu_register_function(kAcvdCmfcMgrDelDtor,     hook_acvd_cmfc_mgr_del_dtor);
    ppu_register_function(kAcvdRayCastMgrFlipNop,  hook_acvd_raycast_mgr_flip_nop);
    ppu_register_function(kAcvdRayCastMgrFlipBody, hook_acvd_raycast_mgr_flip_body);
    ppu_register_function(kAcvdRayCastTaskExec,    hook_acvd_raycast_task_exec);
    ppu_register_function(kAcvdRayCastPairDoneThk, hook_acvd_raycast_pair_done);
    ppu_register_function(kAcvdRayCastPairDone,    hook_acvd_raycast_pair_done);
#endif
}

void entity_safety_acvd_damage_pre(uint32_t obj_va, uint32_t* out_prev_owner_ref)
{
    const DamageObjSanitizeResult r =
        sanitize_damage_obj_pre(live_guest_mem(), obj_va, kAcvdDamageObjLayout, out_prev_owner_ref);
    log_damage_sanitize("ACVD", obj_va, r);
}

void entity_safety_acvd_damage_post(uint32_t obj_va, uint32_t prev_owner_ref)
{
    sanitize_damage_obj_post(live_guest_mem(), obj_va, kAcvdDamageObjLayout, prev_owner_ref);
}

#else /* ACV_ENTITY_SAFETY_UNIT_TEST */

void entity_safety_install_hooks() {}
void entity_safety_acv_damage_pre(uint32_t, uint32_t* out_prev_owner_ref)
{
    if (out_prev_owner_ref) *out_prev_owner_ref = 0u;
}
void entity_safety_acv_damage_post(uint32_t, uint32_t) {}
void entity_safety_acvd_install_hooks() {}
void entity_safety_acvd_damage_pre(uint32_t, uint32_t* out_prev_owner_ref)
{
    if (out_prev_owner_ref) *out_prev_owner_ref = 0u;
}
void entity_safety_acvd_damage_post(uint32_t, uint32_t) {}

#endif /* ACV_ENTITY_SAFETY_UNIT_TEST */

} // namespace acv

#include "acv_entity_safety.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

void wr_be16(uint8_t* mem, uint32_t ea, uint16_t v)
{
    mem[ea + 0] = static_cast<uint8_t>(v >> 8);
    mem[ea + 1] = static_cast<uint8_t>(v & 0xFFu);
}

uint16_t rd_be16(const uint8_t* mem, uint32_t ea)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(mem[ea + 0]) << 8) | mem[ea + 1]);
}

void wr_be32(uint8_t* mem, uint32_t ea, uint32_t v)
{
    mem[ea + 0] = static_cast<uint8_t>(v >> 24);
    mem[ea + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    mem[ea + 2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    mem[ea + 3] = static_cast<uint8_t>(v & 0xFFu);
}

uint32_t rd_be32(const uint8_t* mem, uint32_t ea)
{
    return (static_cast<uint32_t>(mem[ea + 0]) << 24) |
           (static_cast<uint32_t>(mem[ea + 1]) << 16) |
           (static_cast<uint32_t>(mem[ea + 2]) << 8)  |
            static_cast<uint32_t>(mem[ea + 3]);
}

void test_atomic_be16_contention()
{
    /* Simulate ACV Entity::refcount at +0x88 with adjacent +0x8A sentinel bytes. */
    alignas(16) uint8_t buf[0x100]{};
    constexpr uint32_t kRefOff = 0x88u;
    wr_be16(buf, kRefOff, 100u);
    wr_be16(buf, kRefOff + 2u, 0xCAFEu);
    wr_be16(buf, kRefOff - 2u, 0xBEEFu);

    /* Single-thread wrap/sign sanity */
    assert(acv::entity_atomic_be16_fetch_add(buf + kRefOff, 1) == 100);
    assert(rd_be16(buf, kRefOff) == 101u);
    assert(acv::entity_atomic_be16_fetch_add(buf + kRefOff, -1) == 101);
    assert(rd_be16(buf, kRefOff) == 100u);
    assert(rd_be16(buf, kRefOff + 2u) == 0xCAFEu);
    assert(rd_be16(buf, kRefOff - 2u) == 0xBEEFu);

    /* Multi-thread contention reproducing tid=1 / RAYCAST / AI simultaneous AddRef/Release */
    constexpr int kThreads = 8;
    constexpr int kIters   = 40000;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < kIters; ++i) {
                acv::entity_atomic_be16_fetch_add(buf + kRefOff, 1);
                acv::entity_atomic_be16_fetch_add(buf + kRefOff, -1);
                if (t % 2 == 0) {
                    acv::entity_atomic_be16_fetch_add(buf + kRefOff, 1);
                } else {
                    acv::entity_atomic_be16_fetch_add(buf + kRefOff, -1);
                }
            }
        });
    }
    for (auto& th : threads) th.join();

    /* Net delta = 0 across balanced pairs + 4*(+kIters) + 4*(-kIters) = 0 -> exact 100. */
    assert(rd_be16(buf, kRefOff) == 100u);
    assert(rd_be16(buf, kRefOff + 2u) == 0xCAFEu);
    assert(rd_be16(buf, kRefOff - 2u) == 0xBEEFu);
}

void test_atomic_be32_contention()
{
    alignas(16) uint8_t buf[0x100]{};
    constexpr uint32_t kRefOff = 0x88u;
    wr_be32(buf, kRefOff, 50u);
    wr_be32(buf, kRefOff + 4u, 0x12345678u);

    constexpr int kThreads = 6;
    constexpr int kIters   = 30000;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < kIters; ++i) {
                acv::entity_atomic_be32_fetch_add(buf + kRefOff, 1);
                acv::entity_atomic_be32_fetch_add(buf + kRefOff, -1);
                if (t == 0) acv::entity_atomic_be32_fetch_add(buf + kRefOff, 1);
            }
        });
    }
    for (auto& th : threads) th.join();

    assert(rd_be32(buf, kRefOff) == static_cast<uint32_t>(50 + kIters));
    assert(rd_be32(buf, kRefOff + 4u) == 0x12345678u);
}

void test_issue14_destroyed_cmfc_vtable(const acv::DamageObjLayout& layout)
{
    /* Fake flat guest RAM: main image [0x1000, 0x3000), heap [0x4000, 0x8000). */
    std::vector<uint8_t> ram(0x8000u, 0u);
    const acv::GuestMemView mem{ ram.data(), 0x1000u, 0x3000u, 0x4000u, 0x8000u };

    constexpr uint32_t kLiveEntityVt = 0x00002000u; /* inside main_start..main_end */
    constexpr uint32_t kDmgVa        = 0x00004000u;
    constexpr uint32_t kDeadOwnerVa  = 0x00005000u;
    constexpr uint32_t kDeadHitVa    = 0x00005400u;
    constexpr uint32_t kLiveOwnerObj = 0x00005800u;

    /* Put destroyed CMfcObject vtable in both owner_ref and hit_ref (exact Issue #14 state). */
    wr_be32(ram.data(), kDeadOwnerVa + 0x00u, layout.cmfc_object_vt);
    wr_be32(ram.data(), kDeadOwnerVa + 0x10u, 0x43F359A9u); /* 486.70f world coord */
    wr_be32(ram.data(), kDeadHitVa   + 0x00u, layout.cmfc_object_vt);

    wr_be32(ram.data(), kDmgVa + layout.raw_shooter_off, kDeadOwnerVa);
    wr_be32(ram.data(), kDmgVa + layout.owner_ptr_off,   kLiveOwnerObj);
    wr_be32(ram.data(), kDmgVa + layout.owner_ref_off,   kDeadOwnerVa);
    wr_be32(ram.data(), kDmgVa + layout.hit_ref_off,     kDeadHitVa);

    uint32_t prev_owner_ref = 0xFFFFFFFFu;
    const auto r = acv::sanitize_damage_obj_pre(mem, kDmgVa, layout, &prev_owner_ref);
    assert(r.cleared_destroyed_owner_ref);
    assert(!r.released_orphan_dead_owner);
    assert(r.cleared_destroyed_hit_ref);
    assert(prev_owner_ref == 0u);
    assert(rd_be32(ram.data(), kDmgVa + layout.owner_ptr_off)   == 0u);
    assert(rd_be32(ram.data(), kDmgVa + layout.owner_ref_off)   == 0u);
    assert(rd_be32(ram.data(), kDmgVa + layout.raw_shooter_off) == 0u);
    assert(rd_be32(ram.data(), kDmgVa + layout.hit_ref_off)     == 0u);

    /* Separate destroyed raw_shooter while owner_ref is live: clears ONLY raw_shooter. */
    constexpr uint32_t kLiveEntityVa = 0x00006000u;
    wr_be32(ram.data(), kLiveEntityVa + 0x00u, kLiveEntityVt);
    ram[kLiveEntityVa + layout.entity_state_off] = 0u; /* state 0 = alive */
    if (layout.refcount_is_u32) wr_be32(ram.data(), kLiveEntityVa + layout.entity_refcount_off, 2u);
    else                        wr_be16(ram.data(), kLiveEntityVa + layout.entity_refcount_off, 2u);

    wr_be32(ram.data(), kDmgVa + layout.raw_shooter_off, kDeadOwnerVa);
    wr_be32(ram.data(), kDmgVa + layout.owner_ptr_off,   kLiveOwnerObj);
    wr_be32(ram.data(), kDmgVa + layout.owner_ref_off,   kLiveEntityVa);
    wr_be32(ram.data(), kDmgVa + layout.hit_ref_off,     kLiveEntityVa);

    const auto r2 = acv::sanitize_damage_obj_pre(mem, kDmgVa, layout, &prev_owner_ref);
    assert(!r2.cleared_destroyed_owner_ref);
    assert(!r2.released_orphan_dead_owner);
    assert(r2.cleared_destroyed_raw_shooter);
    assert(!r2.cleared_destroyed_hit_ref);
    assert(prev_owner_ref == kLiveEntityVa);
    assert(rd_be32(ram.data(), kDmgVa + layout.owner_ref_off)   == kLiveEntityVa);
    assert(rd_be32(ram.data(), kDmgVa + layout.owner_ptr_off)   == kLiveOwnerObj);
    assert(rd_be32(ram.data(), kDmgVa + layout.raw_shooter_off) == 0u);
    assert(rd_be32(ram.data(), kDmgVa + layout.hit_ref_off)     == kLiveEntityVa);
}

void test_orphan_dead_owner_release_and_post_lockstep(const acv::DamageObjLayout& layout)
{
    std::vector<uint8_t> ram(0x8000u, 0u);
    const acv::GuestMemView mem{ ram.data(), 0x1000u, 0x3000u, 0x4000u, 0x8000u };

    constexpr uint32_t kLiveEntityVt = 0x00002000u;
    constexpr uint32_t kDmgVa        = 0x00004000u;
    constexpr uint32_t kOwnerVa      = 0x00005000u;
    constexpr uint32_t kOwnerCtrl    = 0x00005800u;

    /* Case 1: owner_ptr == 0 with IsDead() owner_ref (ACV 0x00C89B60 skip bug). */
    wr_be32(ram.data(), kOwnerVa + 0x00u, kLiveEntityVt);
    ram[kOwnerVa + layout.entity_state_off] = static_cast<uint8_t>(3u << 3); /* state 3 -> IsDead() */
    if (layout.refcount_is_u32) wr_be32(ram.data(), kOwnerVa + layout.entity_refcount_off, 2u);
    else                        wr_be16(ram.data(), kOwnerVa + layout.entity_refcount_off, 2u);

    wr_be32(ram.data(), kDmgVa + layout.owner_ptr_off,   0u);
    wr_be32(ram.data(), kDmgVa + layout.owner_ref_off,   kOwnerVa);
    wr_be32(ram.data(), kDmgVa + layout.raw_shooter_off, kOwnerVa);

    uint32_t prev_ref = 0u;
    const auto r = acv::sanitize_damage_obj_pre(mem, kDmgVa, layout, &prev_ref);
    assert(r.released_orphan_dead_owner);
    assert(prev_ref == 0u);
    assert(rd_be32(ram.data(), kDmgVa + layout.owner_ref_off) == 0u);
    assert(rd_be32(ram.data(), kDmgVa + layout.raw_shooter_off) == 0u);
    if (layout.refcount_is_u32) assert(rd_be32(ram.data(), kOwnerVa + layout.entity_refcount_off) == 1u);
    else                        assert(rd_be16(ram.data(), kOwnerVa + layout.entity_refcount_off) == 1u);

    /* Case 2: owner_ptr != 0 with dead owner_ref -> pre leaves intact for DamageObj::Update
     * so game's normal release runs, then post-hook clears raw_shooter in lockstep! */
    wr_be32(ram.data(), kDmgVa + layout.owner_ptr_off,   kOwnerCtrl);
    wr_be32(ram.data(), kDmgVa + layout.owner_ref_off,   kOwnerVa);
    wr_be32(ram.data(), kDmgVa + layout.raw_shooter_off, kOwnerVa);

    const auto r2 = acv::sanitize_damage_obj_pre(mem, kDmgVa, layout, &prev_ref);
    assert(!r2.any());
    assert(prev_ref == kOwnerVa);

    /* Simulate DamageObj::Update (0x00C89B54) releasing owner_ref & zeroing owner_ptr/owner_ref
     * while forgetting to clear raw_shooter (+0x2A8 / +0x2B8). */
    wr_be32(ram.data(), kDmgVa + layout.owner_ptr_off, 0u);
    wr_be32(ram.data(), kDmgVa + layout.owner_ref_off, 0u);
    assert(acv::sanitize_damage_obj_post(mem, kDmgVa, layout, prev_ref));
    assert(rd_be32(ram.data(), kDmgVa + layout.raw_shooter_off) == 0u);

    /* Case 3: if owner_ref is still non-zero after Update, raw_shooter is NOT cleared. */
    wr_be32(ram.data(), kDmgVa + layout.owner_ref_off,   kOwnerVa);
    wr_be32(ram.data(), kDmgVa + layout.raw_shooter_off, kOwnerVa);
    assert(!acv::sanitize_damage_obj_post(mem, kDmgVa, layout, kOwnerVa));
    assert(rd_be32(ram.data(), kDmgVa + layout.raw_shooter_off) == kOwnerVa);
}

void test_cmfc_singleton_guard()
{
    /* ACV singleton BSS = 0x020EBDD8, freed heap Entity from Issue #14 = 0x417E7220 */
    assert(acv::cmfc_singleton_dtor_target_valid(0x020EBDD8u, 0x020EBDD8u, 0x020EBDD8u));
    assert(acv::cmfc_singleton_dtor_target_valid(0x020EBDD8u, 0u, 0x020EBDD8u));
    assert(!acv::cmfc_singleton_dtor_target_valid(0x417E7220u, 0x020EBDD8u, 0x020EBDD8u));
    assert(!acv::cmfc_singleton_dtor_target_valid(0u, 0x020EBDD8u, 0x020EBDD8u));

    /* ACVD singleton BSS = 0x021C9CB0 */
    assert(acv::cmfc_singleton_dtor_target_valid(0x021C9CB0u, 0x021C9CB0u, 0x021C9CB0u));
    assert(!acv::cmfc_singleton_dtor_target_valid(0x417E7220u, 0x021C9CB0u, 0x021C9CB0u));

    /* Entity::IsDead bitfield extraction */
    assert(!acv::entity_is_dead_byte(0u << 3));
    assert(!acv::entity_is_dead_byte(1u << 3));
    assert(!acv::entity_is_dead_byte(2u << 3));
    assert(acv::entity_is_dead_byte(3u << 3));
    assert(acv::entity_is_dead_byte(static_cast<uint8_t>((3u << 3) | 0xC7u)));
}

void test_static_heap_slab_window(const acv::DamageObjLayout& layout)
{
    /* Main [0x1000, 0x3000), sys_memory bump [0x4000, 0x6000), uncommitted gap [0x6000, 0x9000),
     * dedicated DLStaticHeap slab [0x9000, 0xB000). */
    std::vector<uint8_t> ram(0xC000u, 0u);
    const acv::GuestMemView mem{ ram.data(), 0x1000u, 0x3000u, 0x4000u, 0x6000u, 0x9000u, 0xB000u };

    constexpr uint32_t kLiveEntityVt  = 0x00002000u;
    constexpr uint32_t kDmgVa         = 0x00004000u;
    constexpr uint32_t kSlabEntityVa  = 0x00009400u;
    constexpr uint32_t kGapInvalidVa  = 0x00007400u;

    wr_be32(ram.data(), kSlabEntityVa, kLiveEntityVt);
    if (layout.refcount_is_u32) {
        wr_be32(ram.data(), kSlabEntityVa + layout.entity_refcount_off, 2u);
    } else {
        wr_be16(ram.data(), kSlabEntityVa + layout.entity_refcount_off, 2u);
    }

    wr_be32(ram.data(), kDmgVa + layout.owner_ref_off, kSlabEntityVa);
    wr_be32(ram.data(), kDmgVa + layout.owner_ptr_off, kSlabEntityVa);
    wr_be32(ram.data(), kDmgVa + layout.hit_ref_off,   kGapInvalidVa);

    uint32_t prev_owner = 0u;
    const auto res = acv::sanitize_damage_obj_pre(mem, kDmgVa, layout, &prev_owner);
    assert(!res.cleared_destroyed_owner_ref);
    assert(res.cleared_destroyed_hit_ref);
    assert(prev_owner == kSlabEntityVa);
    assert(rd_be32(ram.data(), kDmgVa + layout.owner_ref_off) == kSlabEntityVa);
    assert(rd_be32(ram.data(), kDmgVa + layout.hit_ref_off) == 0u);
}

void test_issue70_world_raycast_pair_guards()
{
    std::vector<uint8_t> ram(0x9000u, 0u);
    const acv::GuestMemView mem{ ram.data(), 0x1000u, 0x3000u, 0x4000u, 0x8800u };

    constexpr uint32_t kPairVa   = 0x4100u;
    constexpr uint32_t kResultVa = 0x5000u;

    /* 1. Valid types 1..6 with valid heap result -> allow_dispatch = true. */
    for (uint32_t rtype = 1u; rtype <= 6u; ++rtype) {
        wr_be32(ram.data(), kPairVa + 0x24u, 0xCAFE0001u);
        wr_be32(ram.data(), kPairVa + 0x50u, rtype);
        wr_be32(ram.data(), kPairVa + 0x54u, 0x00000005u);
        const auto chk = acv::sanitize_world_raycast_pair_callback(mem, kPairVa, kResultVa);
        assert(chk.allow_dispatch);
        assert(chk.raycast_type == rtype);
        assert(!chk.cleared_or_invalid_type);
        assert(rd_be32(ram.data(), kPairVa + 0x24u) == 0xCAFE0001u);
    }

    /* 2. Exact Issue #70 race: FlipAndDispatchBatch called Clear() (pair+0x50 == 0,
     *    bit 31 of pair+0x54 == 0) while tid=12 still had pair+0x24 in flight. */
    wr_be32(ram.data(), kPairVa + 0x24u, 0xBEEF1234u);
    wr_be32(ram.data(), kPairVa + 0x50u, 0u);
    wr_be32(ram.data(), kPairVa + 0x54u, 0x00000003u);
    {
        const auto chk = acv::sanitize_world_raycast_pair_callback(mem, kPairVa, kResultVa);
        assert(!chk.allow_dispatch);
        assert(chk.raycast_type == 0u);
        assert(chk.cleared_or_invalid_type);
        assert(rd_be32(ram.data(), kPairVa + 0x24u) == 0u);
        assert(rd_be32(ram.data(), kPairVa + 0x54u) == 0x00000003u);
    }

    /* 3. Out-of-range raycast_type > 6 -> retires handle AND sets bit 31 so callers don't spin. */
    wr_be32(ram.data(), kPairVa + 0x24u, 0xBEEF5678u);
    wr_be32(ram.data(), kPairVa + 0x50u, 99u);
    wr_be32(ram.data(), kPairVa + 0x54u, 0x00000003u);
    {
        const auto chk = acv::sanitize_world_raycast_pair_callback(mem, kPairVa, kResultVa);
        assert(!chk.allow_dispatch);
        assert(chk.cleared_or_invalid_type);
        assert(rd_be32(ram.data(), kPairVa + 0x24u) == 0u);
        assert(rd_be32(ram.data(), kPairVa + 0x54u) == 0x80000003u);
    }

    /* 4. Unmapped pair_va or unmapped result_va rejected cleanly. */
    {
        const auto bad_pair = acv::sanitize_world_raycast_pair_callback(mem, 0x3800u, kResultVa);
        assert(!bad_pair.allow_dispatch);
        assert(bad_pair.invalid_pair_ptr);

        wr_be32(ram.data(), kPairVa + 0x24u, 0x11112222u);
        wr_be32(ram.data(), kPairVa + 0x50u, 2u);
        wr_be32(ram.data(), kPairVa + 0x54u, 0x00000001u);
        const auto bad_res = acv::sanitize_world_raycast_pair_callback(mem, kPairVa, 0x3800u);
        assert(!bad_res.allow_dispatch);
        assert(bad_res.invalid_result_ptr);
        assert(rd_be32(ram.data(), kPairVa + 0x24u) == 0u);
        assert(rd_be32(ram.data(), kPairVa + 0x54u) == 0x80000001u);
    }

    /* 5. WorldRayCastPairManager pre-flip in-flight detector (circular wrap + chunk counter). */
    constexpr uint32_t kMgrVa   = 0x6000u;
    constexpr uint32_t kPairsVa = 0x7000u; /* 8 slots * 0x58 = 0x2C0 bytes */
    wr_be32(ram.data(), kMgrVa + 0x0Cu, kPairsVa);
    wr_be32(ram.data(), kMgrVa + 0x10u, 8u);
    wr_be32(ram.data(), kMgrVa + 0x18u, 2u);  /* slice[0]: start=2, count=3 */
    wr_be32(ram.data(), kMgrVa + 0x1Cu, 3u);
    wr_be32(ram.data(), kMgrVa + 0x20u, 6u);  /* slice[1]: start=6, count=4 -> wraps 6,7,0,1 */
    wr_be32(ram.data(), kMgrVa + 0x24u, 4u);
    wr_be32(ram.data(), kMgrVa + 0x28u, 0u);  /* active=0 -> old slice is slice[1] */
    wr_be32(ram.data(), kMgrVa + 0x158u, kMgrVa);
    wr_be32(ram.data(), kMgrVa + 0x160u, 0u);
    assert(!acv::world_raycast_pair_mgr_has_inflight_old_slice(mem, kMgrVa));

    /* Unsubmitted chunks remaining -> in-flight. */
    wr_be32(ram.data(), kMgrVa + 0x160u, 12u);
    assert(acv::world_raycast_pair_mgr_has_inflight_old_slice(mem, kMgrVa));
    wr_be32(ram.data(), kMgrVa + 0x160u, 0u);

    /* Wrapped slot 1 in inactive slice[1] still has in-flight raycast handle -> detected! */
    wr_be32(ram.data(), kPairsVa + 1u * 0x58u + 0x24u, 0x77770001u);
    assert(acv::world_raycast_pair_mgr_has_inflight_old_slice(mem, kMgrVa));

    /* Active slice[0] slot 3 handle does NOT block clearing inactive slice[1]. */
    wr_be32(ram.data(), kPairsVa + 1u * 0x58u + 0x24u, 0u);
    wr_be32(ram.data(), kPairsVa + 3u * 0x58u + 0x24u, 0x77770002u);
    assert(!acv::world_raycast_pair_mgr_has_inflight_old_slice(mem, kMgrVa));
}

} // namespace

int main()
{
    test_atomic_be16_contention();
    test_atomic_be32_contention();
    test_issue14_destroyed_cmfc_vtable(acv::kAcvDamageObjLayout);
    test_issue14_destroyed_cmfc_vtable(acv::kAcvdDamageObjLayout);
    test_orphan_dead_owner_release_and_post_lockstep(acv::kAcvDamageObjLayout);
    test_orphan_dead_owner_release_and_post_lockstep(acv::kAcvdDamageObjLayout);
    test_cmfc_singleton_guard();
    test_static_heap_slab_window(acv::kAcvDamageObjLayout);
    test_static_heap_slab_window(acv::kAcvdDamageObjLayout);
    test_issue70_world_raycast_pair_guards();
    std::printf("test_acv_entity_safety: ALL PASS\n");
    return 0;
}

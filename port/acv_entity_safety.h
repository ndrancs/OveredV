#pragma once

#include <cstdint>

#include "overed_sku.h"

namespace acv {

/* Guest memory layout parameters for Entity / DamageObj safety guards.
 * Shared across Armored Core V (BLUS30516 v01.03) and Armored Core: Verdict Day
 * (BLUS31194 v01.02) with title-specific struct offsets and vtable addresses. */
struct DamageObjLayout {
    uint32_t raw_shooter_off;     /* Unrefcounted shooter Entity* (+0x2A8 ACV, +0x2B8 ACVD) */
    uint32_t owner_ptr_off;       /* Owner message receiver ptr   (+0x380 ACV, +0x388 ACVD) */
    uint32_t hit_ref_off;         /* Refcounted hit target Entity*(+0x388 ACV, +0x390 ACVD) */
    uint32_t owner_ref_off;       /* Refcounted owner Entity*     (+0x38C ACV, +0x394 ACVD) */
    uint32_t entity_state_off;    /* Entity lifecycle state byte  (+0x85 both)              */
    uint32_t entity_refcount_off; /* Entity refcount offset       (+0x88 both)              */
    uint32_t cmfc_object_vt;      /* Base ~CMfcObject() vtable    (0x01B7AAD0 / 0x01CF6ED8) */
    bool     refcount_is_u32;     /* false: ACV int16_t, true: ACVD int32_t                 */
};

inline constexpr DamageObjLayout kAcvDamageObjLayout{
    0x2A8u, 0x380u, 0x388u, 0x38Cu, 0x85u, 0x88u, 0x01B7AAD0u, false,
};

inline constexpr DamageObjLayout kAcvdDamageObjLayout{
    0x2B8u, 0x388u, 0x390u, 0x394u, 0x85u, 0x88u, 0x01CF6ED8u, true,
};

inline DamageObjLayout damage_obj_layout_for_sku(const overed::SkuDescriptor& sku)
{
    const auto& es = sku.entity_safety;
    return DamageObjLayout{
        es.raw_shooter_off,
        es.owner_ptr_off,
        es.hit_ref_off,
        es.owner_ref_off,
        es.entity_state_off,
        es.entity_refcount_off,
        es.cmfc_object_vt,
        es.refcount_is_u32 != 0u,
    };
}

/* Valid committed guest address windows for safe read/write checks. */
struct GuestMemView {
    uint8_t* base;
    uint32_t main_start;
    uint32_t main_end;
    uint32_t heap_start;
    uint32_t heap_end;
    uint32_t static_heap_start = 0u;
    uint32_t static_heap_end   = 0u;
};

struct DamageObjSanitizeResult {
    bool cleared_destroyed_owner_ref   = false;
    bool released_orphan_dead_owner    = false;
    bool cleared_destroyed_raw_shooter = false;
    bool cleared_destroyed_hit_ref     = false;

    bool any() const
    {
        return cleared_destroyed_owner_ref || released_orphan_dead_owner ||
               cleared_destroyed_raw_shooter || cleared_destroyed_hit_ref;
    }
};

/* Lock-free atomic big-endian fetch-add for Entity::refcount (+0x88).
 * Returns the previous host-order value prior to adding `delta`. */
int16_t entity_atomic_be16_fetch_add(uint8_t* ptr, int16_t delta);
int32_t entity_atomic_be32_fetch_add(uint8_t* ptr, int32_t delta);

/* Matches Entity::IsDead (ACV 0x00298F60 / ACVD 0x002E36B4):
 * ((*(uint8_t*)(entity + 0x85) >> 3) & 7) > 2. */
inline bool entity_is_dead_byte(uint8_t state_byte)
{
    return ((state_byte >> 3) & 7u) > 2u;
}

/* Pre-Update DamageObj sanitization:
 *  1. Clears owner_ref / owner_ptr (and matching raw_shooter) if owner_ref already
 *     ran ~CMfcObject() (vtable == cmfc_object_vt) or points to invalid memory.
 *  2. Fixes FromSoftware's DamageObj::Update skip when owner_ptr == NULL while
 *     owner_ref points to a dead Entity (releases owner_ref atomically and clears).
 *  3. Clears destroyed raw_shooter (+0x2A8 / +0x2B8) and hit_ref (+0x388 / +0x390).
 * Writes the sanitized live owner_ref to *out_prev_owner_ref (when non-null). */
DamageObjSanitizeResult sanitize_damage_obj_pre(const GuestMemView& mem,
                                                uint32_t obj_va,
                                                const DamageObjLayout& layout,
                                                uint32_t* out_prev_owner_ref = nullptr);

/* Post-Update DamageObj sanitization:
 * When DamageObj::Update releases owner_ref (prev_owner_ref != 0 -> post == 0),
 * clears raw_shooter (+0x2A8 / +0x2B8) in lockstep if it still aliases
 * prev_owner_ref, preventing subsequent UAF in func_00BBA860 (0x00BBAD00 /
 * 0x00BA31B0) and DamageObj::Update (+0x2A8->vt[+0x24]()) after Entity GC.
 * Returns true if raw_shooter was cleared. */
bool sanitize_damage_obj_post(const GuestMemView& mem,
                              uint32_t obj_va,
                              const DamageObjLayout& layout,
                              uint32_t prev_owner_ref);

/* Validates whether a call to the CMfcObject DLRuntimeClass singleton destructor
 * (located immediately at CMfcObject_vt + 0x18 / + 0x1C in .rodata) targets the
 * legitimate static BSS singleton rather than a freed heap CMfcObject whose
 * vtable[+0x18/+0x1C] walked out of bounds. */
bool cmfc_singleton_dtor_target_valid(uint32_t this_va,
                                      uint32_t singleton_ptr_val,
                                      uint32_t expected_bss_va);

struct WorldRayCastCallbackCheck {
    bool     allow_dispatch          = false;
    uint32_t raycast_type            = 0u;
    bool     invalid_pair_ptr        = false;
    bool     invalid_result_ptr      = false;
    bool     cleared_or_invalid_type = false;
};

/* Returns true if WorldRayCastPairManager (0x58-byte pair slots) still has
 * unsubmitted chunks (mgr + 0x160 != 0) or an in-flight async Havok raycast
 * handle (pair + 0x24 != 0) inside the inactive slice about to be Clear()ed
 * by FlipAndDispatchBatch (ACV 0x00D17F64 / ACVD 0x00D1D37C). */
bool world_raycast_pair_mgr_has_inflight_old_slice(const GuestMemView& mem,
                                                   uint32_t mgr_va);

/* Validates WorldRayCastPair::OnRayCastFinished (ACV 0x00D1A8A8 / ACVD 0x00D1FF80)
 * before the switch on pair->raycast_type (+0x50). If FlipAndDispatchBatch
 * wrapped and Clear()ed the slot while tid=12 (RAYCAST) still had the pair's
 * raycast in flight (raycast_type == 0), retires pair + 0x24 = 0 cleanly and
 * returns allow_dispatch = false instead of triggering DL_PANIC at
 * WorldRayCastPair.cpp(292/293) (GitHub Issue #70). */
WorldRayCastCallbackCheck sanitize_world_raycast_pair_callback(const GuestMemView& mem,
                                                               uint32_t pair_va,
                                                               uint32_t result_va);

/* Runtime hook installers & DamageObj::Update wrappers. */
void entity_safety_set_static_heap_range(uint32_t start_ea, uint32_t end_ea);
void entity_safety_install_hooks();
void entity_safety_acv_damage_pre(uint32_t obj_va, uint32_t* out_prev_owner_ref);
void entity_safety_acv_damage_post(uint32_t obj_va, uint32_t prev_owner_ref);

void entity_safety_acvd_install_hooks();
void entity_safety_acvd_damage_pre(uint32_t obj_va, uint32_t* out_prev_owner_ref);
void entity_safety_acvd_damage_post(uint32_t obj_va, uint32_t prev_owner_ref);

} // namespace acv

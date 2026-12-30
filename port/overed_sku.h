#pragma once
/*
 * OveredV — Multi-SKU Descriptor, Memory Layout & PPU/SPU Hook Table Catalog (#63).
 *
 * Dual C17 / C++20 header-only table decoupling single-SKU BLUS30516 v01.03 and
 * BLUS31194 v01.02 PPU/SPU virtual addresses, TOCs, save-dir prefixes, and NPWR
 * communication IDs into explicit per-SKU descriptors across all 12 PS3 regional
 * and PSN digital releases of Armored Core V and Armored Core: Verdict Day.
 *
 * Zero game bytes, keys, or copyrighted data are contained in this file.
 */

#ifdef __cplusplus
#  include <cctype>
#  include <cstdint>
#  include <cstdlib>
#  include <cstring>
#  include <string>
#else
#  include <stdint.h>
#  include <stdlib.h>
#  include <string.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum OveredTitleIdC {
    OVERED_TITLE_ACV  = 0,
    OVERED_TITLE_ACVD = 1,
};

enum OveredSkuIdC {
    /* Armored Core V (NPWR03050_00) */
    OVERED_SKU_ACV_BLUS30516  = 0,  /* US Blu-ray Disc (req v01.03) — ACTIVE */
    OVERED_SKU_ACV_BLJM60378  = 1,  /* JP Blu-ray Disc (req v01.04) — Milestone 8 #64 */
    OVERED_SKU_ACV_BLES01440  = 2,  /* EU Blu-ray Disc (req v01.03) — Milestone 8 #65 */
    OVERED_SKU_ACV_BLAS50448  = 3,  /* Asia Blu-ray Disc (req v01.03) — Milestone 8 #65 */
    OVERED_SKU_ACV_NPUB30992  = 4,  /* US PSN Digital (req v01.03) — Milestone 8 #65 */

    /* Armored Core: Verdict Day (NPWR04749_00) */
    OVERED_SKU_ACVD_BLUS31194 = 5,  /* US Blu-ray Disc (req v01.02) — ACTIVE */
    OVERED_SKU_ACVD_BLJM61014 = 6,  /* JP Blu-ray Disc (req v01.03) — Milestone 8 #64 */
    OVERED_SKU_ACVD_BLES01898 = 7,  /* EU Blu-ray Disc (req v01.02) — Milestone 8 #65 */
    OVERED_SKU_ACVD_BLAS50618 = 8,  /* Asia Blu-ray Disc (req v01.02) — Milestone 8 #65 */
    OVERED_SKU_ACVD_NPUB31245 = 9,  /* US PSN Digital (req v01.02) — Milestone 8 #65 */
    OVERED_SKU_ACVD_NPEB01440 = 10, /* EU PSN Digital (req v01.02) — Milestone 8 #65 */
    OVERED_SKU_ACVD_NPJB00370 = 11, /* JP PSN Digital (req v01.03) — Milestone 8 #64 */

    OVERED_SKU_COUNT          = 12
};

typedef struct OveredSkuTocElfTable {
    uint32_t primary_toc;
    uint32_t secondary_toc;
    uint32_t code_lo;
    uint32_t code_hi;
    uint32_t vtable_lo;
    uint32_t vtable_hi;
    uint32_t opd_lo;
    uint32_t opd_hi;
    uint32_t toc_lo;
    uint32_t toc_hi;
} OveredSkuTocElfTable;

typedef struct OveredSkuSpuTable {
    uint32_t jq_edgegeom_ea;
    uint32_t jq_edgegeom_size;
    uint32_t jq_edgegeom_ls;
    uint32_t jq_io_ls;
    uint32_t edge_ring_record_ea;
    uint32_t spu_inflate_ea;
    uint32_t spu_disp_ea;
    uint32_t spu_fmod_ea;
    uint32_t ppu_memcpy_ea;
} OveredSkuSpuTable;

typedef struct OveredSkuHeapTable {
    uint32_t dl_temp_sys_alloc_ea;
    uint32_t dl_temp_sys_free_ea;
    uint32_t dl_temp_alloc_lr_lo;
    uint32_t dl_temp_alloc_lr_hi;
    uint32_t dl_temp_tls_neg_off;
    uint32_t static_reg_hook_fn_ea;
    uint32_t static_expected_reg_r4;
    uint32_t static_expected_reg_r5;
    uint32_t static_ptr_global_ea;
    uint32_t static_heap_ea;
    uint32_t static_adapter_ea;
    uint32_t static_adapter_buf_off;
    uint32_t static_old_size_bytes;
    uint32_t static_helper_toc;
    uint32_t static_unreg_adapter_fn_ea;
    uint32_t static_heap_ctor_fn_ea;
    uint32_t static_heap_init_fn_ea;
    uint32_t static_reg_range_fn_ea;
} OveredSkuHeapTable;

typedef struct OveredSkuMoSyncTable {
    uint32_t mgr_ptr_ea;
    uint32_t ring_off;
} OveredSkuMoSyncTable;

typedef struct OveredSkuEntitySafetyTable {
    uint32_t raw_shooter_off;
    uint32_t owner_ptr_off;
    uint32_t hit_ref_off;
    uint32_t owner_ref_off;
    uint32_t entity_state_off;
    uint32_t entity_refcount_off;
    uint32_t cmfc_object_vt;
    uint32_t refcount_is_u32;
    uint32_t entity_addref_ea;
    uint32_t entity_release_ea;
    uint32_t mini_entity_addref_ea;
    uint32_t mini_entity_release_ea;
    uint32_t cmfc_mgr_dtor_ea;
    uint32_t cmfc_mgr_del_dtor_ea;
    uint32_t cmfc_mgr_singleton_ptr_ea;
    uint32_t cmfc_mgr_singleton_bss_ea;
    uint32_t raycast_mgr_flip_nop_ea;
    uint32_t raycast_mgr_flip_body_ea;
    uint32_t raycast_pair_done_thunk_ea;
    uint32_t raycast_pair_done_ea;
    uint32_t raycast_task_exec_ea;
} OveredSkuEntitySafetyTable;

typedef struct OveredSkuParticleSortTable {
    uint32_t sort_helper_ea;
    uint32_t depth_key_thunk_ea;
    uint32_t depth_key_fn_ea;
} OveredSkuParticleSortTable;

typedef struct OveredSkuVisualClarityTable {
    uint64_t fp_scan_grade;
    uint64_t fp_line_noise;
    uint64_t fp_make_line_noise;
    uint64_t fp_boost_distort;
} OveredSkuVisualClarityTable;

typedef struct OveredSkuFpsTable {
    uint32_t default_flip_ea;
    uint32_t default_set_flip_mode_ea;
    uint32_t skip_flip_ea;
    uint32_t skip_set_flip_mode_ea;
    uint32_t move_ctrl_approach_ea;
    uint32_t move_ctrl_post_update_ea;
    uint32_t move_ctrl_kick_move_ea;
    uint32_t kick_action_update_ea;
    uint32_t body_col_entry_ea;
    uint32_t damage_obj_set_xform_ea;
    uint32_t damage_obj_base_set_xform_ea;
    uint32_t damage_obj_update_ea;
    uint32_t ow_param_rate_getter_ea;
    uint32_t vt_ow_param;
    uint32_t ac_behavior_timer_set_ea;
    uint32_t sub_move_ctrl_update_ea;
    uint32_t sub_move_wrap1_ea;
    uint32_t sub_move_wrap2_ea;
    uint32_t sub_move_wrap3_ea;
    uint32_t sub_move_wrap4_ea;
    uint32_t ac_action_helper_ea;
    uint32_t enemy_blade_update1_ea;
    uint32_t enemy_blade_wrap0_ea;
    uint32_t enemy_blade_wrap1_ea;
    uint32_t enemy_blade_wrap2_ea;
    uint32_t enemy_blade_wrap3_ea;
    uint32_t enemy_blade_wrap4_ea;
    uint32_t blade_hit_shape1_ea;
    uint32_t blade_hit_shape2_ea;
    uint32_t enemy_behav_update_ea;
    uint32_t enemy_weapon_trig_ea;
    uint32_t enemy_blade_update2_ea;
    uint32_t cam_follow_update1_ea;
    uint32_t cam_follow_update2_ea;
    uint32_t cam_follow_update3_ea;
    uint32_t cam_ctrl_update_ea;
    uint32_t unac_ai_caller1_ea;
    uint32_t unac_ai_caller1_thunk_ea;
    uint32_t unac_ai_caller2_ea;
    uint32_t unac_ai_caller3_ea;
    uint32_t unac_ai_caller3_thunk_ea;
    uint32_t unac_target_update_ea;
    uint32_t unac_target_thunk_ea;
    uint32_t ai_tactical_virtual_ea;
    uint32_t ai_tactical_thunk_ea;
    uint32_t ac_ai_ctrl_virtual1_ea;
    uint32_t ac_ai_ctrl_virtual2_ea;
    uint32_t net_vs_scene_thunk_ea;
    uint32_t net_vs_scene_update_ea;
    uint32_t net_vs_rate_ctrl_ptr_off;
    uint32_t cam_lerp20_const_ea;
    uint32_t cam_lerp90_const_ea;
    uint32_t cam_lerp10_const_ea;
    uint32_t pad_repeat_start_ea;
    uint32_t pad_repeat_interval_ea;
    /* Exclusive literal-pool float live-patch EAs */
    uint32_t lit_ffx_fmod_teardown_ea;
    uint32_t lit_ow_charge_decay_ea;
    uint32_t lit_enemy_vdrag01_ea;
    uint32_t lit_enemy_vdrag03_ea;
    uint32_t lit_ffx_particle_fade_ea;
    uint32_t lit_havok_step1_ea;
    uint32_t lit_havok_step2_ea;
    uint32_t lit_body_dirty_eps_ea;
    uint32_t lit_body_bvh_eps_ea;
} OveredSkuFpsTable;

typedef struct OveredSkuCameraTable {
    uint32_t cam_desc_get_view_ea;
    uint32_t draw_exec_thunk_ea;
    uint32_t draw_exec_ea;
    uint32_t scene_cull_main_ea;
    uint32_t scene_dispatch_ea;
    uint32_t scene_dispatch_t1_ea;
    uint32_t scene_dispatch_t2_ea;
    uint32_t scene_clear_combat_ea;
    uint32_t scene_clear_garage_ea;
    uint32_t deferred_cam_setup_ea;
    uint32_t occ_build_ea;
    uint32_t occ_update_ea;
    uint32_t occ_update_thunk_ea;
    uint32_t occ_update2_ea;
    uint32_t occ_base_ea;
    uint32_t occ_idx_ea;
    uint32_t world_frustum_ea;
    uint32_t hud_pass_draw_ea;
    uint32_t friend_emblem_coop_ea;
    uint32_t friend_emblem_vs_ea;
    uint32_t combat_csm_split_ea;
    uint32_t vtbl_sniper_mode_hud;
    uint32_t aux_occ_restore_ea;
    uint32_t aux_occ_build_ea;
    uint32_t aux_occ_rebuild_ea;
    uint32_t world_vis_update_ea;
    uint32_t world_vis_thunk_ea;
    uint32_t lr_set_near_far_caller;
    uint32_t lr_set_viewport_caller;
    uint32_t toc_frustum_build;
    uint32_t debug_lod_all_off_ea;
} OveredSkuCameraTable;

typedef struct OveredSkuWorldTable {
    uint32_t global_flow_obj_ptr_ea;
    uint32_t global_des_doc_ptr_ea;
    uint32_t vtbl_part_holder_owned;
    uint32_t vtbl_part_holder_shop;
    uint32_t vtbl_server_parts_param;
    uint32_t flow_obj_get_active_doc_ea;
    uint32_t save_dlc_validate_ea;
    uint32_t title_flow_init_ea;
    uint32_t world_sortie_enter_ea;
    uint32_t versus_briefing_action_ea;
    uint32_t lobby_manager_enter_ea;
    uint32_t setup_job_builder_ea;
    uint32_t server_iface_init_ea;
    uint32_t part_holder_set_server_param_ea;
    uint32_t server_get_item_data_ea;
    uint32_t server_client_init_ea;
    uint32_t server_get_single_item_data_ea;
    uint32_t server_get_junk_shop_item_ea;
    uint32_t server_get_parts_shop_item_ea;
    uint32_t server_get_shop_single_item_ea;
    uint32_t login_tick_ea;
    /* Verdict War (ACVD) World Mode slots & hooks */
    uint32_t host_utf16_slot_ea;
    uint32_t regulation_url_slot_ea;
    uint32_t regulation_pem_slot_ea;
    uint32_t default_battlefield_ea;
    uint32_t rpc_on_response_ea;
} OveredSkuWorldTable;

typedef struct OveredSkuUiMouseTable {
    uint32_t app_menu_system_ptr_ea;
    uint32_t mgr_tick_fn_ea;
    uint32_t locksight_mgr_update_ea;
    uint32_t toc_menu_text;
    uint32_t fn_list2d_get_cursor_rect_ea;
    uint32_t fn_list1d_get_cursor_rect_ea;
    uint32_t fn_short_key_guide_draw_ea;
    uint32_t fn_decal_set_update_ea;
    uint32_t fn_emblem_edit_update_ea;
    uint32_t fn_decal_paste_update_ea;
    uint32_t vt_grid_ctrl_ex;
    uint32_t vt_team_chat;
    uint32_t vt_world_mission_map_dialog;
    uint32_t vt_short_key_guide;
    uint32_t vt_key_guide_modal;
    uint32_t vt_emblem_piece_select;
    uint32_t vt_emblem_select;
    uint32_t vt_emblem_layer_list;
    uint32_t vt_emblem_edit_scene;
    uint32_t vt_decal_layer_list;
    uint32_t vt_decal_set_scene;
    uint32_t vt_decal_set_ok_cancel;
    uint32_t vt_decal_paste_scene;
    uint32_t vt_paint_base_dialog;
    uint32_t vt_scene_script_message_map;
    uint32_t vt_message_box_dialog;
    uint32_t vt_option_dialog;
    uint32_t vt_ac45_design_dialog;
    uint32_t vt_shop_buy_custom_dialog;
    uint32_t vt_slider_ctrl;
    uint32_t vt_sub_dialog_container;
    uint32_t vt_sub_button;
} OveredSkuUiMouseTable;

typedef struct OveredSkuWelcomeTable {
    uint32_t boot_msg_start_ea;
    uint32_t welcome_tips_init_ea;
    uint32_t welcome_tips_update_ea;
    uint32_t vt_boot_msg_task;
    uint32_t vt_boot_msg_desc;
    uint32_t vt_welcome_owner;
    uint32_t vt_welcome_notice;
} OveredSkuWelcomeTable;

typedef struct OveredSkuDevtoolsTable {
    uint32_t app_instance_ea;
    uint32_t debug_setting_ea;
    uint32_t scr_is_menu_debug_ea;
    uint32_t scr_is_menu_debug_opd_ea;
    uint32_t scr_is_menu_debug_stub_ea;
    uint32_t init_scene_slot_ptr_ea;
    uint32_t init_scene_orig_str_ea;
    uint32_t init_scene_scratch_va;
    uint32_t map_list_paths[3];
    uint32_t mission_list_paths[4];
} OveredSkuDevtoolsTable;

typedef struct OveredSkuDecalFixTable {
    uint32_t decal_part_select_update_ea;
} OveredSkuDecalFixTable;

typedef struct OveredSkuDescriptorC {
    int                         sku_id;                  /* enum OveredSkuIdC */
    int                         title_id;                /* enum OveredTitleIdC */
    const char*                 serial;                  /* e.g. "BLUS30516", "BLJM61014" */
    const char*                 region_code;             /* "US" | "JP" | "EU" | "ASIA" | "US-PSN" | "EU-PSN" | "JP-PSN" */
    const char*                 region_label;            /* "US" | "Japan" | "Europe" | "Asia" | ... */
    const char*                 media_kind;              /* "Blu-ray Disc" | "PSN Digital" */
    const char*                 display_name;            /* "Armored Core V" | "Armored Core: Verdict Day" */
    const char*                 required_update_version; /* "01.03" | "01.04" | "01.02" */
    const char*                 np_comm_id;              /* "NPWR03050_00" | "NPWR04749_00" */
    const char*                 np_service_id;           /* "UP0700-BLUS30516_00", etc. */
    const char*                 dlc_rap_name;            /* Primary DLC unlock/catalog RAP filename */
    const char*                 dlc_game_dir;            /* Optional dev_hdd0/game/<DLC_DIR> */
    const char*                 save_dir_prefix;         /* "BLUS30516", "BLJM60378", ... */
    const char*                 save_game_dir;           /* "BLUS30516GAMEDAT0C8" | "BLUS31194GAME20C8" */
    const char*                 save_paint_dir;          /* "BLUS30516PAINT014"   | "BLUS31194PAINT2014" */
    const char*                 save_design_dir;         /* "BLUS30516ASSMBLY064" | "BLUS31194DESIGN2064" */
    const char*                 save_design_alt_prefix;  /* "BLUS30516DESDOC"     | "BLUS31194ASSMB2064" */
    const char*                 save_unac_dir;           /* ""                    | "BLUS31194UNAC064" */
    const char*                 pso_game_tag;            /* "BLUS30516-01.03"     | "BLUS31194-01.01" */
    const char*                 roadmap_issue;           /* "" (ready) | "#64" (JP) | "#65" (EU/Asia/PSN) */
    uint32_t                    gprog_min_bytes;         /* 0x38510u | 0x16B38u */
    int                         hooks_ready;             /* 1 = lifted & verified, 0 = recognized unlifted SKU */
    OveredSkuTocElfTable        toc_elf;
    OveredSkuSpuTable           spu;
    OveredSkuHeapTable          heap;
    OveredSkuMoSyncTable        mo_sync;
    OveredSkuEntitySafetyTable  entity_safety;
    OveredSkuParticleSortTable  particle_sort;
    OveredSkuVisualClarityTable visual_clarity;
    OveredSkuFpsTable           fps;
    OveredSkuCameraTable        camera;
    OveredSkuWorldTable         world;
    OveredSkuUiMouseTable       ui_mouse;
    OveredSkuWelcomeTable       welcome;
    OveredSkuDevtoolsTable      devtools;
    OveredSkuDecalFixTable      decal_fix;
} OveredSkuDescriptorC;

static inline char overed_sku_ascii_upper_(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

/* Normalizes e.g. "blus-30516" or "UP0700-BLUS31194_00-..." to a 9-char PS3 serial ("BLUS30516").
 * Writes "" and returns 0 if no 4-letter + 5-digit PS3 serial is present. */
static inline int overed_extract_ps3_serial_c(const char* raw, char out_serial[10])
{
    out_serial[0] = '\0';
    if (!raw || !raw[0]) return 0;
    for (const char* p = raw; *p; ++p) {
        char c0 = overed_sku_ascii_upper_(p[0]);
        if (c0 != 'B' && c0 != 'N') continue;
        char letters[4];
        int li = 0;
        const char* q = p;
        while (*q && li < 4) {
            char u = overed_sku_ascii_upper_(*q);
            if (u >= 'A' && u <= 'Z') {
                letters[li++] = u;
                ++q;
            } else {
                break;
            }
        }
        if (li != 4) continue;
        if (!(letters[0] == 'B' && letters[1] == 'L') &&
            !(letters[0] == 'N' && letters[1] == 'P')) {
            continue;
        }
        if (*q == '-' || *q == '_' || *q == ' ') ++q;
        char digits[5];
        int di = 0;
        while (*q && di < 5) {
            if (*q >= '0' && *q <= '9') {
                digits[di++] = *q;
                ++q;
            } else {
                break;
            }
        }
        if (di == 5 && !(*q >= '0' && *q <= '9')) {
            memcpy(out_serial, letters, 4);
            memcpy(out_serial + 4, digits, 5);
            out_serial[9] = '\0';
            return 1;
        }
    }
    return 0;
}

#define OVERED_SKU_ZERO_SUBTABLES_ \
    /* toc_elf (10) */        { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* spu (9) */             { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* heap (18) */           { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* mo_sync (2) */         { 0u, 0u }, \
    /* entity_safety (21) */  { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* particle_sort (3) */   { 0u, 0u, 0u }, \
    /* visual_clarity (4) */  { 0ULL, 0ULL, 0ULL, 0ULL }, \
    /* fps (64) */            { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, \
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, \
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, \
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* camera (31) */         { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, \
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* world (26) */          { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, \
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* ui_mouse (32) */       { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, \
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* welcome (7) */         { 0u, 0u, 0u, 0u, 0u, 0u, 0u }, \
    /* devtools (10) */       { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, { 0u, 0u, 0u }, { 0u, 0u, 0u, 0u } }, \
    /* decal_fix (1) */       { 0u }

static inline const OveredSkuDescriptorC* overed_sku_catalog_c(void)
{
    static const OveredSkuDescriptorC kCatalog[OVERED_SKU_COUNT] = {
        /* 0: OVERED_SKU_ACV_BLUS30516 — US Armored Core V v01.03 (ACTIVE) */
        {
            OVERED_SKU_ACV_BLUS30516,
            OVERED_TITLE_ACV,
            "BLUS30516", "US", "US", "Blu-ray Disc",
            "Armored Core V", "01.03",
            "NPWR03050_00", "UP0700-BLUS30516_00",
            "UP0700-BLUS30516_00-ACVDLC0000010000.rap", "",
            "BLUS30516", "BLUS30516GAMEDAT0C8", "BLUS30516PAINT014",
            "BLUS30516ASSMBLY064", "BLUS30516DESDOC", "",
            "BLUS30516-01.03", "",
            0x38510u, 1,
            /* toc_elf */
            {
                0x01D0E298u, 0x01D0E298u,
                0x00010000u, 0x01A00000u,
                0x01B00000u, 0x01C10000u,
                0x01C00000u, 0x01D20000u,
                0x01D00000u, 0x02000000u,
            },
            /* spu */
            {
                0x01A25580u, 0xAC20u, 0x07C00u, 0x12880u, 0x020F0E80u,
                0x01A06C00u, 0x01A20380u, 0x01AA1200u, 0x0016BE94u,
            },
            /* heap */
            {
                0x001E83F0u, 0x001E8210u, 0x01260D8Cu, 0x01260EE8u, 28140u,
                0x011E6720u, 0x01C09408u, 2u,
                0x01F42C70u, 0x01F42C80u, 0x01F42CE0u, 0x0Cu,
                4u * 1024u * 1024u, 0x01D0E298u,
                0x011B43C8u, 0x01209F18u, 0x0120A320u, 0x011B44C8u,
            },
            /* mo_sync */
            { 0x02157EA0u, 0xA0u },
            /* entity_safety */
            {
                0x2A8u, 0x380u, 0x388u, 0x38Cu, 0x85u, 0x88u, 0x01B7AAD0u, 0u,
                0x00C8C038u, 0x00C8C048u, 0x00CBB9BCu, 0x00CBB998u,
                0x010A3098u, 0x010A3048u, 0x020EBDD0u, 0x020EBDD8u,
                0x00D17F64u, 0x00D17F68u, 0u, 0x00D1A8A8u, 0x00D1AF14u,
            },
            /* particle_sort */
            { 0x0166C274u, 0u, 0x0167D560u },
            /* visual_clarity */
            {
                0x732df126817cf0f3ULL,
                0x05006a89be8e200fULL,
                0xa46bf09fbdc2f91aULL,
                0x4c83462429063a85ULL,
            },
            /* fps */
            {
                0x0117ABE0u, 0x0117AE68u, 0x011ABD60u, 0x011AC518u,
                0x00A88120u, 0x00A8B6F0u, 0x00A8C4D8u, 0x00AC5E80u,
                0x00B01680u, 0x00299108u, 0x00C8CB08u, 0x00C895E0u,
                0x001FDD08u, 0x01B541C0u, 0x00B7C194u,
                0x00A92F9Cu, 0x0102FD9Cu, 0x0102FFC8u, 0u, 0u,
                0x00B4E098u,
                0x00BAD7D8u, 0x00BADBE8u, 0x0102BA48u, 0x0102BAC4u, 0x0102BD74u, 0x0102BDF0u,
                0x00BB6120u, 0x00BB6968u, 0x00BB943Cu, 0x00BE3134u, 0x00C5CF18u,
                0x00DC9EC8u, 0x00DCA0ACu, 0x00DCA2FCu, 0x00A0BF80u,
                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
                0x00FA5B0Cu, 0x00FA5B10u, 0x00069BA4u,
                0x01BE71FCu, 0x01BE7374u, 0x01BE7208u,
                0u, 0u,
                0x01BD83E4u, 0x01BD7020u, 0x01BD378Cu, 0x01BD3794u,
                0x01BD4440u, 0x01BCE300u, 0x01BEE0F8u, 0x01BB3078u, 0x01BB3084u,
            },
            /* camera */
            {
                0x00DC3BF8u, 0x001CA8F4u, 0x001CA8F8u,
                0x00A3CC1Cu, 0x00A51A30u, 0x00A51BB4u, 0x00A51BB8u,
                0x009FCAD4u, 0x005E4B6Cu, 0u,
                0u, 0x00A2E238u, 0x00A2E234u, 0u, 0u, 0u,
                0x00A06ED8u, 0x00A0B950u, 0x0060D238u, 0x0062F928u,
                0x00A30070u, 0x01B22DF0u,
                0u, 0u, 0x010D3640u, 0u, 0u,
                0x0019AD90u, 0u, 0x01D0E298u, 0x01D12F0Cu,
            },
            /* world */
            {
                0x01F455D4u, 0x01E01C00u,
                0x01B74DF8u, 0x01B74E20u, 0x01B74E48u,
                0x001C3C54u, 0x001C75E0u, 0x006DFDACu, 0x0082A2E4u,
                0x0087B3A8u, 0x0088E368u, 0x009890A8u, 0x00FCF1E8u,
                0x01000440u, 0x016F3730u, 0x016F4F2Cu, 0x016F6FC8u,
                0x016F7020u, 0x016F704Cu, 0x016F7078u, 0x018B3730u,
                0u, 0u, 0u, 0u, 0u,
            },
            /* ui_mouse */
            {
                0x01F433C0u, 0x011C6BC4u, 0x00CF16D0u, 0x01D0E298u,
                0x0049F978u, 0x0049FC78u, 0x00500C70u,
                0x0092EEB0u, 0x00936DB8u, 0x00920888u,
                0x01B174E0u, 0x01B1E248u, 0x01B1ED98u, 0x01B1BB88u, 0x01B1BBF0u,
                0x01B1B380u, 0x01B44F88u, 0x01B45AE0u, 0u,
                0x01B445F8u, 0x01B44E00u, 0x01B44F20u, 0u,
                0x01B1D418u, 0x01B37490u, 0x01B1C8C0u, 0x01B23B18u,
                0x01B1AA98u, 0x01B211C8u, 0x01B17918u, 0x01B179E0u, 0x01B17A48u,
            },
            /* welcome */
            {
                0x00986250u, 0x00825E48u, 0x00827E50u,
                0x01B4A240u, 0x01B4A380u, 0x01B36AD8u, 0x01B36B60u,
            },
            /* devtools */
            {
                0x01F433C0u, 0x01D12BCCu, 0x006EACCCu, 0u, 0u,
                0x01BC0294u, 0x0194BDF0u, 0x019465D0u,
                { 0x0194F860u, 0x01950548u, 0x01951FB0u },
                { 0x01949880u, 0x0194FD50u, 0x019502A0u, 0x01950B68u },
            },
            /* decal_fix */
            { 0x0092CE50u },
        },

        /* 1: OVERED_SKU_ACV_BLJM60378 — JP Armored Core V (req v01.04, unlifted) */
        {
            OVERED_SKU_ACV_BLJM60378,
            OVERED_TITLE_ACV,
            "BLJM60378", "JP", "Japan", "Blu-ray Disc",
            "Armored Core V", "01.04",
            "NPWR03050_00", "JP0506-BLJM60378_00",
            "", "",
            "BLJM60378", "BLJM60378GAMEDAT0C8", "BLJM60378PAINT014",
            "BLJM60378ASSMBLY064", "BLJM60378DESDOC", "",
            "BLJM60378-01.04", "#64",
            0x38510u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 2: OVERED_SKU_ACV_BLES01440 — EU Armored Core V (req v01.03, unlifted) */
        {
            OVERED_SKU_ACV_BLES01440,
            OVERED_TITLE_ACV,
            "BLES01440", "EU", "Europe", "Blu-ray Disc",
            "Armored Core V", "01.03",
            "NPWR03050_00", "EP0700-BLES01440_00",
            "", "",
            "BLES01440", "BLES01440GAMEDAT0C8", "BLES01440PAINT014",
            "BLES01440ASSMBLY064", "BLES01440DESDOC", "",
            "BLES01440-01.03", "#65",
            0x38510u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 3: OVERED_SKU_ACV_BLAS50448 — Asia Armored Core V (req v01.03, unlifted) */
        {
            OVERED_SKU_ACV_BLAS50448,
            OVERED_TITLE_ACV,
            "BLAS50448", "ASIA", "Asia", "Blu-ray Disc",
            "Armored Core V", "01.03",
            "NPWR03050_00", "HP0700-BLAS50448_00",
            "", "",
            "BLAS50448", "BLAS50448GAMEDAT0C8", "BLAS50448PAINT014",
            "BLAS50448ASSMBLY064", "BLAS50448DESDOC", "",
            "BLAS50448-01.03", "#65",
            0x38510u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 4: OVERED_SKU_ACV_NPUB30992 — US PSN Digital Armored Core V (req v01.03, unlifted) */
        {
            OVERED_SKU_ACV_NPUB30992,
            OVERED_TITLE_ACV,
            "NPUB30992", "US-PSN", "US PSN Digital", "PSN Digital",
            "Armored Core V", "01.03",
            "NPWR03050_00", "UP0700-NPUB30992_00",
            "", "",
            "BLUS30516", "BLUS30516GAMEDAT0C8", "BLUS30516PAINT014",
            "BLUS30516ASSMBLY064", "BLUS30516DESDOC", "",
            "NPUB30992-01.03", "#65",
            0x38510u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 5: OVERED_SKU_ACVD_BLUS31194 — US Armored Core: Verdict Day v01.02 (ACTIVE) */
        {
            OVERED_SKU_ACVD_BLUS31194,
            OVERED_TITLE_ACVD,
            "BLUS31194", "US", "US", "Blu-ray Disc",
            "Armored Core: Verdict Day", "01.02",
            "NPWR04749_00", "UP0700-BLUS31194_00",
            "UP0700-BLUS31194_00-ACVDCATALOG00100.rap", "BLUS31194_DLC",
            "BLUS31194", "BLUS31194GAME20C8", "BLUS31194PAINT2014",
            "BLUS31194DESIGN2064", "BLUS31194ASSMB2064", "BLUS31194UNAC064",
            "BLUS31194-01.01", "",
            0x16B38u, 1,
            /* toc_elf */
            {
                0x01DACEC0u, 0x01DDCDF0u,
                0x00010000u, 0x01A80000u,
                0x01C70000u, 0x01D20000u,
                0x01D27000u, 0x01DA5000u,
                0x01D00000u, 0x02000000u,
            },
            /* spu */
            {
                0x01B8CC00u, 0xACA0u, 0x07C00u, 0x12900u, 0u,
                0x01B9D200u, 0x01B87900u, 0x01BA7A00u, 0x0018225Cu,
            },
            /* heap */
            {
                0x001E2350u, 0x001E1E14u, 0x012B8554u, 0x012B86A8u, 28256u,
                0x013269E8u, 0x01D289A8u, 2u,
                0x01F6DF10u, 0x01F6DF20u, 0x01F6E060u, 0x0Cu,
                4u * 1024u * 1024u, 0x01DDCDF0u,
                0x012B6E88u, 0x012BC128u, 0x012BC828u, 0x012B6F88u,
            },
            /* mo_sync */
            { 0x02235D64u, 0x98u },
            /* entity_safety */
            {
                0x2B8u, 0x388u, 0x390u, 0x394u, 0x85u, 0x88u, 0x01CF6ED8u, 1u,
                0u, 0u, 0u, 0u,
                0x011BB5C0u, 0x011BB57Cu, 0x021C9CA8u, 0x021C9CB0u,
                0x00D1D37Cu, 0x00D1D380u, 0x00D1FF7Cu, 0x00D1FF80u, 0x00D20584u,
            },
            /* particle_sort */
            { 0x0178D0ECu, 0x0179BB3Cu, 0x0179BB40u },
            /* visual_clarity */
            {
                0xc939086d8cffb56eULL,
                0x05006a89be8e200fULL,
                0x2b95d5ad7220c1d6ULL,
                0x4c83462429063a85ULL,
            },
            /* fps */
            {
                0x014938A0u, 0x01493B68u, 0x014940A0u, 0x0149493Cu,
                0x00A8EFE0u, 0x00A9227Cu, 0x00A93020u, 0x00AC06E0u,
                0x00AF68D0u, 0x002E3790u, 0x00C983A8u, 0x00C948C8u,
                0x003363F4u, 0x01CCCD90u, 0x00B61FB0u,
                0x00A9C0FCu, 0x00F0BB18u, 0x00F0BD1Cu, 0x00A946F0u, 0x00A943C0u,
                0u,
                0x00B97610u, 0x00B979C8u, 0u, 0u, 0u, 0u,
                0x00B9F0D8u, 0x00B9F920u, 0x00BA1888u, 0x00BECC20u, 0x00C6F4F8u,
                0x011487C8u, 0x011489A0u, 0x01148BE4u, 0x00A18408u,
                0x002F4AD0u, 0x01A6B7D4u, 0x002F8BD4u, 0x002F9FC0u, 0x002FA4E8u,
                0x00303B60u, 0x01A6FFB4u, 0x003EA740u, 0x003EA73Cu,
                0x0030D5C0u, 0x003163D4u,
                0x00EA9014u, 0x00EA9018u, 0x000960BCu,
                0x01DDC2DCu, 0x01DDC44Cu, 0x01DDC2E8u,
                0x01DF5590u, 0x01DF5594u,
                0x01DC8A60u, 0x01DC7D64u, 0x01DC5EA0u, 0u,
                0x01DC6414u, 0x01DC1C68u, 0x01DD3724u, 0x01DD744Cu, 0u,
            },
            /* camera */
            {
                0x01141F18u, 0x00F76C14u, 0x00F76C18u,
                0x00A47A58u, 0x00A5B7C0u, 0x00A5B934u, 0x00A5B938u,
                0x00A06B40u, 0x0065CCB0u, 0x00A321F0u,
                0x00A37D78u, 0x00A38350u, 0x00A3834Cu, 0x00A39510u,
                0x01FDAA30u, 0x01FDB7D8u,
                0x00A13424u, 0x00A17E10u, 0x00681440u, 0x006A2408u,
                0x00A3A580u, 0x01C9ACA0u,
                0x011E4214u, 0x011E4830u, 0x011E4F20u,
                0x00A81EC0u, 0x00A81EBCu,
                0x00F69264u, 0x010CD21Cu, 0x01DDCDF0u, 0x01DF59B8u,
            },
            /* world */
            {
                0u, 0u,
                0u, 0u, 0u,
                0u, 0u, 0u, 0u,
                0u, 0u, 0u, 0u,
                0u, 0u, 0x019B7EA8u, 0u,
                0u, 0u, 0u, 0x019C2B40u,
                0x01A8DE58u, 0x01A8E2B0u, 0x01B6B130u, 0x00E94318u, 0x01846CF8u,
            },
            /* ui_mouse */
            {
                0x01F72A5Cu, 0x012C55D4u, 0x00CF8868u, 0x01DDCDF0u,
                0x004CBFC0u, 0x004CC380u, 0x00519968u,
                0u, 0x008D4918u, 0x008BF5B8u,
                0x01C8C7E0u, 0u, 0x01C94510u, 0x01C90958u, 0u,
                0u, 0u, 0u, 0x01CB9240u,
                0u, 0u, 0u, 0x01CB7F98u,
                0x01C923E8u, 0x01CA9620u, 0x01C914A8u, 0x01CF1B68u,
                0u, 0u, 0x01C8CEC8u, 0x01C8CFB0u, 0x01C8D028u,
            },
            /* welcome */
            {
                0x00928D9Cu, 0x007B5EFCu, 0x007B7AF0u,
                0x01CBE600u, 0x01CBE728u, 0x01CA8D08u, 0x01CA8DA0u,
            },
            /* devtools */
            {
                0x01F72A5Cu, 0x01DF5670u, 0u, 0x01D4BB00u, 0x002E3718u,
                0x01DB8E98u, 0x01AB1510u, 0x01B89520u,
                { 0u, 0u, 0u },
                { 0x01AB5558u, 0x01AB90D0u, 0x01ABA500u, 0u },
            },
            /* decal_fix */
            { 0u },
        },

        /* 6: OVERED_SKU_ACVD_BLJM61014 — JP Armored Core: Verdict Day (req v01.03, unlifted) */
        {
            OVERED_SKU_ACVD_BLJM61014,
            OVERED_TITLE_ACVD,
            "BLJM61014", "JP", "Japan", "Blu-ray Disc",
            "Armored Core: Verdict Day", "01.03",
            "NPWR04749_00", "JP0506-BLJM61014_00",
            "", "BLJM61014_DLC",
            "BLJM61014", "BLJM61014GAME20C8", "BLJM61014PAINT2014",
            "BLJM61014DESIGN2064", "BLJM61014ASSMB2064", "BLJM61014UNAC064",
            "BLJM61014-01.03", "#64",
            0x16B38u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 7: OVERED_SKU_ACVD_BLES01898 — EU Armored Core: Verdict Day (req v01.02, unlifted) */
        {
            OVERED_SKU_ACVD_BLES01898,
            OVERED_TITLE_ACVD,
            "BLES01898", "EU", "Europe", "Blu-ray Disc",
            "Armored Core: Verdict Day", "01.02",
            "NPWR04749_00", "EP0700-BLES01898_00",
            "", "BLES01898_DLC",
            "BLES01898", "BLES01898GAME20C8", "BLES01898PAINT2014",
            "BLES01898DESIGN2064", "BLES01898ASSMB2064", "BLES01898UNAC064",
            "BLES01898-01.02", "#65",
            0x16B38u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 8: OVERED_SKU_ACVD_BLAS50618 — Asia Armored Core: Verdict Day (req v01.02, unlifted) */
        {
            OVERED_SKU_ACVD_BLAS50618,
            OVERED_TITLE_ACVD,
            "BLAS50618", "ASIA", "Asia", "Blu-ray Disc",
            "Armored Core: Verdict Day", "01.02",
            "NPWR04749_00", "HP0700-BLAS50618_00",
            "", "BLAS50618_DLC",
            "BLAS50618", "BLAS50618GAME20C8", "BLAS50618PAINT2014",
            "BLAS50618DESIGN2064", "BLAS50618ASSMB2064", "BLAS50618UNAC064",
            "BLAS50618-01.02", "#65",
            0x16B38u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 9: OVERED_SKU_ACVD_NPUB31245 — US PSN Digital Armored Core: Verdict Day (req v01.02, unlifted) */
        {
            OVERED_SKU_ACVD_NPUB31245,
            OVERED_TITLE_ACVD,
            "NPUB31245", "US-PSN", "US PSN Digital", "PSN Digital",
            "Armored Core: Verdict Day", "01.02",
            "NPWR04749_00", "UP0700-NPUB31245_00",
            "", "BLUS31194_DLC",
            "BLUS31194", "BLUS31194GAME20C8", "BLUS31194PAINT2014",
            "BLUS31194DESIGN2064", "BLUS31194ASSMB2064", "BLUS31194UNAC064",
            "NPUB31245-01.02", "#65",
            0x16B38u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 10: OVERED_SKU_ACVD_NPEB01440 — EU PSN Digital Armored Core: Verdict Day (req v01.02, unlifted) */
        {
            OVERED_SKU_ACVD_NPEB01440,
            OVERED_TITLE_ACVD,
            "NPEB01440", "EU-PSN", "Europe PSN Digital", "PSN Digital",
            "Armored Core: Verdict Day", "01.02",
            "NPWR04749_00", "EP0700-NPEB01440_00",
            "", "BLES01898_DLC",
            "BLES01898", "BLES01898GAME20C8", "BLES01898PAINT2014",
            "BLES01898DESIGN2064", "BLES01898ASSMB2064", "BLES01898UNAC064",
            "NPEB01440-01.02", "#65",
            0x16B38u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },

        /* 11: OVERED_SKU_ACVD_NPJB00370 — JP PSN Digital Armored Core: Verdict Day (req v01.03, unlifted) */
        {
            OVERED_SKU_ACVD_NPJB00370,
            OVERED_TITLE_ACVD,
            "NPJB00370", "JP-PSN", "Japan PSN Digital", "PSN Digital",
            "Armored Core: Verdict Day", "01.03",
            "NPWR04749_00", "JP0506-NPJB00370_00",
            "", "BLJM61014_DLC",
            "BLJM61014", "BLJM61014GAME20C8", "BLJM61014PAINT2014",
            "BLJM61014DESIGN2064", "BLJM61014ASSMB2064", "BLJM61014UNAC064",
            "NPJB00370-01.03", "#64",
            0x16B38u, 0,
            OVERED_SKU_ZERO_SUBTABLES_,
        },
    };
    return kCatalog;
}

static inline const OveredSkuDescriptorC* overed_sku_descriptor_c(int sku_id)
{
    const OveredSkuDescriptorC* cat = overed_sku_catalog_c();
    if (sku_id < 0 || sku_id >= OVERED_SKU_COUNT) {
        return &cat[OVERED_SKU_ACV_BLUS30516];
    }
    return &cat[sku_id];
}

static inline const OveredSkuDescriptorC* overed_find_sku_by_serial_c(const char* raw)
{
    char serial[10];
    if (!overed_extract_ps3_serial_c(raw, serial)) return 0;
    const OveredSkuDescriptorC* cat = overed_sku_catalog_c();
    for (int i = 0; i < OVERED_SKU_COUNT; ++i) {
        if (strcmp(cat[i].serial, serial) == 0) {
            return &cat[i];
        }
    }
    return 0;
}

static inline int overed_default_sku_for_title_c(int title_id)
{
    return (title_id == OVERED_TITLE_ACVD)
        ? OVERED_SKU_ACVD_BLUS31194
        : OVERED_SKU_ACV_BLUS30516;
}

static inline int overed_str_has_ci_c_(const char* hay, const char* needle)
{
    if (!hay || !needle || !*needle) return 0;
    for (const char* p = hay; *p; ++p) {
        const char* a = p;
        const char* b = needle;
        while (*a && *b) {
            if (overed_sku_ascii_upper_(*a) != overed_sku_ascii_upper_(*b)) break;
            ++a;
            ++b;
        }
        if (!*b) return 1;
    }
    return 0;
}

static inline const OveredSkuDescriptorC* overed_active_sku_from_env_c(void)
{
    const char* env_keys[4];
    env_keys[0] = getenv("OVERED_SKU");
    env_keys[1] = getenv("PS3_SKU");
    env_keys[2] = getenv("OVERED_TITLE");
    env_keys[3] = getenv("PS3_TITLE");

    for (int i = 0; i < 4; ++i) {
        const char* v = env_keys[i];
        if (!v || !v[0]) continue;
        const OveredSkuDescriptorC* hit = overed_find_sku_by_serial_c(v);
        if (hit) return hit;
    }
    for (int i = 2; i < 4; ++i) {
        const char* t = env_keys[i];
        if (!t || !t[0]) continue;
        if (overed_str_has_ci_c_(t, "acvd") ||
            overed_str_has_ci_c_(t, "npwr04749_00") ||
            overed_str_has_ci_c_(t, "verdict day") ||
            (overed_sku_ascii_upper_(t[0]) == 'V' &&
             overed_sku_ascii_upper_(t[1]) == 'D' && t[2] == '\0')) {
            return overed_sku_descriptor_c(OVERED_SKU_ACVD_BLUS31194);
        }
        break;
    }
    return overed_sku_descriptor_c(OVERED_SKU_ACV_BLUS30516);
}

#ifdef __cplusplus
} /* extern "C" */

namespace overed {

enum class SkuId : int {
    AcvUs_BLUS30516    = OVERED_SKU_ACV_BLUS30516,
    AcvJp_BLJM60378    = OVERED_SKU_ACV_BLJM60378,
    AcvEu_BLES01440    = OVERED_SKU_ACV_BLES01440,
    AcvAsia_BLAS50448  = OVERED_SKU_ACV_BLAS50448,
    AcvUsPsn_NPUB30992 = OVERED_SKU_ACV_NPUB30992,

    AcvdUs_BLUS31194    = OVERED_SKU_ACVD_BLUS31194,
    AcvdJp_BLJM61014    = OVERED_SKU_ACVD_BLJM61014,
    AcvdEu_BLES01898    = OVERED_SKU_ACVD_BLES01898,
    AcvdAsia_BLAS50618  = OVERED_SKU_ACVD_BLAS50618,
    AcvdUsPsn_NPUB31245 = OVERED_SKU_ACVD_NPUB31245,
    AcvdEuPsn_NPEB01440 = OVERED_SKU_ACVD_NPEB01440,
    AcvdJpPsn_NPJB00370 = OVERED_SKU_ACVD_NPJB00370,
};

inline constexpr int kSkuCount = OVERED_SKU_COUNT;

using SkuDescriptor          = OveredSkuDescriptorC;
using SkuTocElfTable         = OveredSkuTocElfTable;
using SkuSpuTable            = OveredSkuSpuTable;
using SkuHeapTable           = OveredSkuHeapTable;
using SkuMoSyncTable         = OveredSkuMoSyncTable;
using SkuEntitySafetyTable   = OveredSkuEntitySafetyTable;
using SkuParticleSortTable   = OveredSkuParticleSortTable;
using SkuVisualClarityTable  = OveredSkuVisualClarityTable;
using SkuFpsTable            = OveredSkuFpsTable;
using SkuCameraTable         = OveredSkuCameraTable;
using SkuWorldTable          = OveredSkuWorldTable;
using SkuUiMouseTable        = OveredSkuUiMouseTable;
using SkuWelcomeTable        = OveredSkuWelcomeTable;
using SkuDevtoolsTable       = OveredSkuDevtoolsTable;
using SkuDecalFixTable       = OveredSkuDecalFixTable;

inline const SkuDescriptor& sku_descriptor(SkuId id)
{
    return *overed_sku_descriptor_c(static_cast<int>(id));
}

inline const SkuDescriptor* find_sku_by_serial(const char* raw)
{
    return overed_find_sku_by_serial_c(raw);
}

inline std::string extract_ps3_serial(const char* raw)
{
    char buf[10] = {};
    if (!overed_extract_ps3_serial_c(raw, buf)) return {};
    return std::string(buf);
}

inline const SkuDescriptor& active_sku_from_env()
{
    return *overed_active_sku_from_env_c();
}

} // namespace overed
#endif /* __cplusplus */

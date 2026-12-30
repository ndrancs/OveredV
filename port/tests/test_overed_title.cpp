#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "acv_entity_safety.h"
#include "dl_static_heap.h"
#include "overed_title.h"

namespace fs = std::filesystem;

static int g_mock_acvd_calls = 0;
static int mock_acvd_resolve(const void*, uint64_t count)
{
    g_mock_acvd_calls += static_cast<int>(count);
    return 0;
}

static void test_setenv_var(const char* k, const char* v)
{
#ifdef _WIN32
    assert(_putenv_s(k, v ? v : "") == 0);
#else
    if (v && v[0]) {
        assert(setenv(k, v, 1) == 0);
    } else {
        assert(unsetenv(k) == 0);
    }
#endif
}

static void test_multi_sku_catalog_and_dispatch()
{
    assert(overed::kSkuCount == 12);

    /* 1. Verify all 12 regional & PSN SKUs have valid serials, NPWR IDs, save prefixes, and hook guards */
    int ready_count = 0;
    for (int i = 0; i < overed::kSkuCount; ++i) {
        const auto& sku = overed::sku_descriptor(static_cast<overed::SkuId>(i));
        assert(sku.sku_id == i);
        assert(sku.serial != nullptr && std::strlen(sku.serial) == 9u);
        assert(overed::find_sku_by_serial(sku.serial) == &sku);
        assert(sku.save_dir_prefix != nullptr && std::strlen(sku.save_dir_prefix) == 9u);
        assert(sku.save_game_dir != nullptr && sku.save_game_dir[0] != '\0');
        assert(sku.np_service_id != nullptr && sku.np_service_id[0] != '\0');
        if (sku.title_id == OVERED_TITLE_ACV) {
            assert(std::strcmp(sku.np_comm_id, "NPWR03050_00") == 0);
            assert(sku.gprog_min_bytes == 0x38510u);
            assert(overed::title_id_from_key(sku.serial) == overed::TitleId::Acv);
        } else {
            assert(sku.title_id == OVERED_TITLE_ACVD);
            assert(std::strcmp(sku.np_comm_id, "NPWR04749_00") == 0);
            assert(sku.gprog_min_bytes == 0x16B38u);
            assert(overed::title_id_from_key(sku.serial) == overed::TitleId::Acvd);
        }
        if (sku.hooks_ready) {
            ++ready_count;
            assert(sku.roadmap_issue[0] == '\0');
            assert(sku.toc_elf.primary_toc != 0u && sku.toc_elf.secondary_toc != 0u);
            assert(sku.spu.jq_edgegeom_ea != 0u && sku.spu.jq_edgegeom_size != 0u);
            assert(sku.heap.static_reg_hook_fn_ea != 0u && sku.heap.dl_temp_sys_alloc_ea != 0u);
            assert(sku.mo_sync.mgr_ptr_ea != 0u);
            assert(sku.fps.default_flip_ea != 0u && sku.camera.cam_desc_get_view_ea != 0u);
            assert(sku.ui_mouse.mgr_tick_fn_ea != 0u && sku.welcome.boot_msg_start_ea != 0u);
        } else {
            assert(sku.roadmap_issue[0] == '#');
            assert(sku.toc_elf.primary_toc == 0u);
            assert(sku.spu.jq_edgegeom_ea == 0u);
            assert(sku.fps.default_flip_ea == 0u);
            assert(acv::dl_static_heap_layout_for_sku(sku).reg_hook_fn_ea == 0u);
        }
    }
    assert(ready_count == 2);

    /* 2. Zero-regression verification of US BLUS30516 v01.03 & BLUS31194 v01.02 addresses & layouts */
    const auto& s_acv  = overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516);
    const auto& s_acvd = overed::sku_descriptor(overed::SkuId::AcvdUs_BLUS31194);
    assert(s_acv.toc_elf.primary_toc == 0x01D0E298u);
    assert(s_acvd.toc_elf.primary_toc == 0x01DACEC0u);
    assert(s_acvd.toc_elf.secondary_toc == 0x01DDCDF0u);
    assert(s_acv.spu.jq_edgegeom_ea == 0x01A25580u && s_acv.spu.jq_edgegeom_size == 0xAC20u && s_acv.spu.jq_io_ls == 0x12880u);
    assert(s_acvd.spu.jq_edgegeom_ea == 0x01B8CC00u && s_acvd.spu.jq_edgegeom_size == 0xACA0u && s_acvd.spu.jq_io_ls == 0x12900u);
    assert(s_acv.mo_sync.mgr_ptr_ea == 0x02157EA0u && s_acv.mo_sync.ring_off == 0xA0u);
    assert(s_acvd.mo_sync.mgr_ptr_ea == 0x02235D64u && s_acvd.mo_sync.ring_off == 0x98u);
    assert(s_acv.decal_fix.decal_part_select_update_ea == 0x0092CE50u);
    assert(s_acvd.decal_fix.decal_part_select_update_ea == 0u);

    const auto d_acv  = acv::damage_obj_layout_for_sku(s_acv);
    const auto d_acvd = acv::damage_obj_layout_for_sku(s_acvd);
    assert(d_acv.raw_shooter_off == acv::kAcvDamageObjLayout.raw_shooter_off &&
           d_acv.cmfc_object_vt == acv::kAcvDamageObjLayout.cmfc_object_vt &&
           d_acv.refcount_is_u32 == acv::kAcvDamageObjLayout.refcount_is_u32);
    assert(d_acvd.raw_shooter_off == acv::kAcvdDamageObjLayout.raw_shooter_off &&
           d_acvd.cmfc_object_vt == acv::kAcvdDamageObjLayout.cmfc_object_vt &&
           d_acvd.refcount_is_u32 == acv::kAcvdDamageObjLayout.refcount_is_u32);

    /* 3. Flexible PS3 serial extraction & environment dispatch */
    assert(overed::extract_ps3_serial("UP0700-BLUS31194_00-ACVDDGPATCH00102") == "BLUS31194");
    assert(overed::extract_ps3_serial("bljm-60378") == "BLJM60378");
    assert(overed::extract_ps3_serial("BLES_01898GAME20C8") == "BLES01898");
    assert(overed::extract_ps3_serial("no-serial-here").empty());

    test_setenv_var("OVERED_SKU", "BLJM61014");
    test_setenv_var("PS3_SKU", "");
    test_setenv_var("OVERED_TITLE", "");
    assert(std::strcmp(overed::active_sku_from_env().serial, "BLJM61014") == 0);
    assert(!overed::active_sku_from_env().hooks_ready);
    assert(overed::active_title_from_env() == overed::TitleId::Acvd);
    /* ACV title query still returns default US ACV SKU while OVERED_SKU targets an ACVD SKU */
    assert(std::strcmp(overed::active_sku_for_title(overed::TitleId::Acv).serial, "BLUS30516") == 0);
    assert(std::strcmp(overed::active_sku_for_title(overed::TitleId::Acvd).serial, "BLJM61014") == 0);

    test_setenv_var("OVERED_SKU", "");
    test_setenv_var("OVERED_TITLE", "acvd");
    assert(std::strcmp(overed::active_sku_from_env().serial, "BLUS31194") == 0);
    assert(overed::active_sku_from_env().hooks_ready == 1);

    test_setenv_var("OVERED_TITLE", "");
    assert(std::strcmp(overed::active_sku_from_env().serial, "BLUS30516") == 0);
}

int main()
{
    std::printf("Running Overed multi-title descriptor & dispatch tests...\n");

    const auto& acv = overed::title_descriptor(overed::TitleId::Acv);
    assert(std::strcmp(acv.key, "acv") == 0);
    assert(std::strcmp(acv.maturity_badge, "BETA") == 0);
    assert(std::strcmp(acv.title_id, "BLUS30516") == 0);
    assert(std::strcmp(acv.update_version, "01.03") == 0);
    assert(std::strcmp(acv.np_comm_id, "NPWR03050_00") == 0);
    assert(std::strcmp(acv.np_service_id, "UP0700-BLUS30516_00") == 0);
    assert(std::strcmp(acv.default_server_host, "v.overed.link") == 0);
    assert(acv.default_world_port == 50017);
    assert(std::strcmp(acv.data_subdir, "") == 0);
    assert(acv.expected_abi == 4 && acv.expected_spu_schema == 6);
    assert(acv.online_enabled && acv.world_enabled && acv.builder_ready);

    const auto& acvd = overed::title_descriptor(overed::TitleId::Acvd);
    assert(std::strcmp(acvd.key, "acvd") == 0);
    assert(std::strcmp(acvd.maturity_badge, "ALPHA") == 0);
    assert(std::strcmp(acvd.title_id, "BLUS31194") == 0);
    assert(std::strcmp(acvd.update_version, "01.02") == 0);
    assert(std::strcmp(acvd.np_comm_id, "NPWR04749_00") == 0);
    assert(std::strcmp(acvd.np_service_id, "UP0700-BLUS31194_00") == 0);
    assert(std::strcmp(acvd.default_server_host, "vd.overed.link") == 0);
    assert(acvd.default_world_port == 50011);
    assert(std::strcmp(acvd.data_subdir, "acvd") == 0);
    assert(std::strcmp(acvd.save_game_dir, "BLUS31194GAME20C8") == 0);
    assert(acvd.gprog_min_bytes == 0x16B38u);
    assert(acvd.expected_abi == 4 && acvd.expected_spu_schema == 6);
    assert(acvd.online_enabled && acvd.world_enabled && acvd.builder_ready);

    /* Key parser */
    assert(overed::title_id_from_key(nullptr) == overed::TitleId::Acv);
    assert(overed::title_id_from_key("") == overed::TitleId::Acv);
    assert(overed::title_id_from_key("acv") == overed::TitleId::Acv);
    assert(overed::title_id_from_key("ACVD") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("vd") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("BLUS31194") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("NPWR04749_00") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("OveredV - Armored Core: Verdict Day") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("OveredV - Armored Core V") == overed::TitleId::Acv);
    assert(overed::title_id_from_key("unknown") == overed::TitleId::Acv);

    /* Data root isolation: ACV preserves base_data_dir unchanged; ACVD isolates under base_data_dir/acvd */
    const fs::path base = fs::path("overedv_data");
    assert(overed::title_root_dir(base, overed::TitleId::Acv) == base);
    assert(overed::title_root_dir(base, overed::TitleId::Acvd) == base / "acvd");

#ifdef _WIN32
    assert(overed::title_module_filename(overed::TitleId::Acv) == "overedv_game.dll");
    assert(overed::title_module_filename(overed::TitleId::Acvd) == "overedvd_game.dll");
#else
    assert(overed::title_module_filename(overed::TitleId::Acv) == "overedv_game.so");
    assert(overed::title_module_filename(overed::TitleId::Acvd) == "overedvd_game.so");
#endif

    /* Official OveredLink host allowlist */
    assert(overed::is_official_overed_host("v.overed.link"));
    assert(overed::is_official_overed_host("V.OVERED.LINK"));
    assert(overed::is_official_overed_host("vd.overed.link"));
    assert(!overed::is_official_overed_host("overed.link"));
    assert(!overed::is_official_overed_host("evil.overed.link"));

    /* Per-title port version & diagnostic log header formatting */
    assert(overed::release_stem_from_host_version("v0.9.13-beta") == "v0.9.13");
    assert(overed::release_stem_from_host_version("v1.0.0") == "v1.0.0");
    assert(overed::release_stem_from_host_version("") == "v0.0.0");
    assert(overed::title_port_version(overed::TitleId::Acv, "v0.9.13-beta") == "v0.9.13-beta");
    assert(overed::title_port_version(overed::TitleId::Acvd, "v0.9.13-beta") == "v0.9.13-alpha");
    assert(overed::title_sku_patch_label(overed::TitleId::Acv) == "BLUS30516 01.03");
    assert(overed::title_sku_patch_label(overed::TitleId::Acvd) == "BLUS31194 01.02");
    assert(overed::title_version_summary(overed::TitleId::Acv, "v0.9.13-beta") ==
           "ACV v0.9.13-beta [BETA, BLUS30516 01.03]");
    assert(overed::title_version_summary(overed::TitleId::Acvd, "v0.9.13-beta") ==
           "ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02]");
    const std::string log_hdr = overed::format_overed_log_version_header(overed::TitleId::Acvd, "v0.9.13-beta");
    assert(log_hdr.find("[OveredV] Host v0.9.13-beta") != std::string::npos);
    assert(log_hdr.find("Active: ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02]") != std::string::npos);
    assert(log_hdr.find("Titles: ACV v0.9.13-beta [BETA, BLUS30516 01.03] ; ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02]") != std::string::npos);

    /* TitleHooks dispatch registry */
    assert(overed::find_title_hooks(overed::TitleId::Acvd) == nullptr);
    overed::register_title_hooks({overed::TitleId::Acvd, mock_acvd_resolve, nullptr});
    const auto* h = overed::find_title_hooks(overed::TitleId::Acvd);
    assert(h != nullptr && h->resolve_lifted != nullptr);
    assert(h->resolve_lifted(nullptr, 42) == 0);
    assert(g_mock_acvd_calls == 42);

    test_multi_sku_catalog_and_dispatch();

    std::printf("ALL OVERED TITLE TESTS PASSED!\n");
    return 0;
}

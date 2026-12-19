/* Standalone ASan/UBSan unit tests for BLUS31194 v01.02 offline ACVD DevTools. */
#include "titles/acvd/acvd_devtools.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

int main()
{
    /* 1. Scene table & alias resolution */
    size_t n_scenes = 0;
    const auto* scenes = acvd::devtools_scene_table(&n_scenes);
    assert(scenes && n_scenes >= 15u);
    assert(std::strcmp(acvd::devtools_resolve_init_scene("viewer"), "AppViewer") == 0);
    assert(std::strcmp(acvd::devtools_resolve_init_scene("  SORTIEDEBUGSETTINGSCENE "),
                       "SortieDebugSettingScene") == 0);
    assert(acvd::devtools_resolve_init_scene("DataImportScene") == nullptr);
    assert(acvd::devtools_resolve_init_scene("") == nullptr);

    /* 2. Verified BLUS31194 vtable lookup */
    assert(std::strcmp(acvd::devtools_scene_name_for_vtable(0x01C9CE50u), "ACVGameScene") == 0);
    assert(std::strcmp(acvd::devtools_scene_name_for_vtable(0x01C9E200u), "AppViewer") == 0);
    assert(std::strcmp(acvd::devtools_scene_name_for_vtable(0x01CA12C0u), "SortieDebugSettingScene") == 0);
    assert(std::strcmp(acvd::devtools_scene_name_for_vtable(0u), "None") == 0);
    assert(std::strcmp(acvd::devtools_scene_name_for_vtable(0xDEADBEEFu), "Unknown") == 0);

    /* 3. Verified shifted g_DebugSetting (0x01DF5670) offsets */
    size_t n_flags = 0;
    const auto* flags = acvd::devtools_flag_table(&n_flags);
    assert(flags && n_flags >= 14u);
    auto check_flag = [](const char* name, uint32_t expected_off) {
        const auto* f = acvd::devtools_find_flag(name);
        assert(f != nullptr);
        assert(f->offset == expected_off);
    };
    check_flag("inf_en", 0x000u);
    check_flag("inf_ammo", 0x004u);
    check_flag("no_hud", 0x008u);
    check_flag("player_invincible", 0x14Cu);
    check_flag("no_ingame_movie", 0x2B0u);
    check_flag("no_hi_model", 0x2B8u);
    check_flag("lod_all_on", 0x344u);
    check_flag("lod_all_off", 0x348u);
    check_flag("wallkick_enemy", 0x3A0u);
    check_flag("show_rating", 0x45Cu);
    check_flag("enemy_invincible", 0x498u);
    assert(acvd::devtools_find_flag("force_slowdown") == nullptr); /* dead UI-only in BLUS31194 */

    /* 4. Flag list & live command parsing */
    std::vector<std::string> unk;
    const auto parsed = acvd::devtools_parse_flag_list(
        "inf_en, no_hud=on; no_ingame_movie=off; bad_flag, enemy_invincible=1", &unk);
    assert(parsed.size() == 4u);
    assert(unk.size() == 1u && unk[0] == "bad_flag");
    assert(parsed[0].spec->offset == 0x000u && parsed[0].value == 1u);
    assert(parsed[1].spec->offset == 0x008u && parsed[1].value == 1u);
    assert(parsed[2].spec->offset == 0x2B0u && parsed[2].value == 1u); /* disable_val=1 */
    assert(parsed[3].spec->offset == 0x498u && parsed[3].value == 1u);

    const auto c1 = acvd::devtools_parse_command("flag inf_ammo on");
    assert(c1.kind == acv::DevCommandKind::SetFlag && c1.flag->offset == 0x004u && c1.u32_arg == 1u);
    const auto c2 = acvd::devtools_parse_command("step 12");
    assert(c2.kind == acv::DevCommandKind::Step && c2.u32_arg == 12u);
    const auto c3 = acvd::devtools_parse_command("pause 0");
    assert(c3.kind == acv::DevCommandKind::Pause && c3.u32_arg == 0u);
    const auto c4 = acvd::devtools_parse_command("fps60 on");
    assert(c4.kind == acv::DevCommandKind::SetFps60 && c4.u32_arg == 1u);

    /* 5. Telemetry JSON formatting */
    acv::DevTelemetrySample s{};
    s.flip_gen = 42u;
    s.mono_ms = 1234u;
    s.fps = 59.94f;
    s.fps60_active = true;
    s.root_scene_vt = 0x01C9CE50u;
    s.active_flags_mask = 0x5u;
    s.has_move_ctrl = true;
    s.dt = 1.0f / 60.0f;
    const std::string js = acvd::devtools_format_telemetry_json(s);
    assert(js.find("\"title\":\"acvd\"") != std::string::npos);
    assert(js.find("\"scene\":\"ACVGameScene\"") != std::string::npos);
    assert(js.find("\"flags_mask\":\"0x5\"") != std::string::npos);

    std::printf("ALL ACVD DEVTOOLS TESTS PASSED\n");
    return 0;
}

#include "acv_devtools.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

int main()
{
    size_t n_scenes = 0, n_flags = 0;
    const auto* scenes = acv::devtools_scene_table(&n_scenes);
    const auto* flags  = acv::devtools_flag_table(&n_flags);
    assert(scenes != nullptr && n_scenes >= 30u);
    assert(flags != nullptr && n_flags >= 14u);

    /* All registered scene names must fit inside the 30-char UTF-16BE scratch buffer. */
    for (size_t i = 0; i < n_scenes; ++i) {
        assert(scenes[i].name != nullptr && std::strlen(scenes[i].name) <= 30u);
        assert(acv::devtools_resolve_init_scene(scenes[i].name) != nullptr);
        if (scenes[i].alias && scenes[i].alias[0]) {
            const char* res = acv::devtools_resolve_init_scene(scenes[i].alias);
            assert(res != nullptr && std::strcmp(res, scenes[i].name) == 0);
        }
    }

    /* Case-insensitive resolution & aliases */
    assert(std::strcmp(acv::devtools_resolve_init_scene("debug"), "SortieDebugSettingScene") == 0);
    assert(std::strcmp(acv::devtools_resolve_init_scene("ACTEST"), "AcTestScene") == 0);
    assert(std::strcmp(acv::devtools_resolve_init_scene("  AppViewer "), "AppViewer") == 0);
    assert(std::strcmp(acv::devtools_resolve_init_scene("movies"), "MovieSelectScene") == 0);
    assert(acv::devtools_resolve_init_scene("NonExistentScene") == nullptr);
    assert(acv::devtools_resolve_init_scene("") == nullptr);

    /* Vtable -> scene name lookup (including non-CreateScene sub-scenes) */
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0u), "None") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0x01B25EE0u), "ACVGameScene") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0x01B27130u), "AppViewer") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0x01B25AC8u), "AcTestScene") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0x01B2C978u), "SortieDebugSettingScene") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0x01B30A40u), "MissionViewer") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0x01B274B8u), "ArenaViewer") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0x01B313A0u), "PolygViewer") == 0);
    assert(std::strcmp(acv::devtools_scene_name_for_vtable(0xDEADBEEFu), "Unknown") == 0);

    /* Flag list parsing */
    std::vector<std::string> unknown;
    const auto parsed = acv::devtools_parse_flag_list(
        "inf_en, PACIFIST=on ; no_hud=0, slowdown_fps=20, bogus_flag, no_ammo=xyz", &unknown);
    assert(parsed.size() == 4u);
    assert(std::strcmp(parsed[0].spec->name, "inf_en") == 0 && parsed[0].value == 1u);
    assert(std::strcmp(parsed[1].spec->name, "pacifist") == 0 && parsed[1].value == 1u);
    assert(std::strcmp(parsed[2].spec->name, "no_hud") == 0 && parsed[2].value == 0u);
    assert(std::strcmp(parsed[3].spec->name, "slowdown_fps") == 0 && parsed[3].value == 20u);
    assert(unknown.size() == 2u);

    /* Live command file parsing */
    {
        auto c = acv::devtools_parse_command("flag inf_en 1");
        assert(c.kind == acv::DevCommandKind::SetFlag && c.flag != nullptr && c.u32_arg == 1u);
    }
    {
        auto c = acv::devtools_parse_command("flag no_ingame_movie on");
        assert(c.kind == acv::DevCommandKind::SetFlag && c.u32_arg == 0u);
    }
    {
        auto c = acv::devtools_parse_command("pause 1");
        assert(c.kind == acv::DevCommandKind::Pause && c.u32_arg == 1u);
    }
    {
        auto c = acv::devtools_parse_command("step 5");
        assert(c.kind == acv::DevCommandKind::Step && c.u32_arg == 5u);
    }
    {
        auto c = acv::devtools_parse_command("step 999999");
        assert(c.kind == acv::DevCommandKind::Step && c.u32_arg == 600u);
    }
    {
        auto c = acv::devtools_parse_command("fps60 on");
        assert(c.kind == acv::DevCommandKind::SetFps60 && c.u32_arg == 1u);
    }
    {
        auto c = acv::devtools_parse_command("clear_flags");
        assert(c.kind == acv::DevCommandKind::ClearFlags);
    }
    {
        auto c = acv::devtools_parse_command("dump");
        assert(c.kind == acv::DevCommandKind::DumpTelemetry);
    }
    {
        auto c = acv::devtools_parse_command("# comment line");
        assert(c.kind == acv::DevCommandKind::Invalid);
    }

    /* Hard online anti-cheat lock */
    assert(acv::devtools_gameplay_cheats_allowed(false) == true);
    assert(acv::devtools_gameplay_cheats_allowed(true) == false);

    /* JSONL telemetry formatting (including NaN/Inf safety) */
    acv::DevTelemetrySample s{};
    s.flip_gen = 42ull;
    s.mono_ms = 1234ull;
    s.fps = 59.94f;
    s.fps60_active = true;
    s.online_locked = false;
    s.root_scene_vt = 0x01B25AC8u;
    s.child_scene_vt = 0x01B30A40u;
    s.has_move_ctrl = true;
    s.vy = 12.5f;
    s.ay = NAN;
    s.kick_frames = 7u;
    s.kick_max_vy = 18.25f;
    s.has_camera = true;
    s.cam_fov_deg = 60.0f;
    s.active_flags_mask = 0x3u;
    const std::string j = acv::devtools_format_telemetry_json(s);
    assert(j.find("\"scene\":\"AcTestScene\"") != std::string::npos);
    assert(j.find("\"child\":\"MissionViewer\"") != std::string::npos);
    assert(j.find("\"kick_frames\":7") != std::string::npos);
    assert(j.find("nan") == std::string::npos && j.find("NaN") == std::string::npos);
    assert(j.find("\"flags_mask\":\"0x3\"") != std::string::npos);

    std::printf("test_acv_devtools: all assertions passed (%zu scenes, %zu live flags)\n",
                n_scenes, n_flags);
    return 0;
}

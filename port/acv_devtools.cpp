#include "acv_devtools.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#ifndef ACV_DEVTOOLS_UNIT_TEST
#  include "overed_title.h"
#  include "ps3emu/ppu_lift.h"
#  include "acv_fps.h"
#  include "acv_sortie_telemetry.h"
extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}
#endif

namespace acv {

namespace {

/* Retail BLUS30516 v01.03 scene factory table (AppSceneContext::CreateScene @ 0x006F5910)
 * plus known child/sub-scene vtables for telemetry identification. */
constexpr DebugSceneSpec kDebugScenes[] = {
    { "ACVGameScene",             "title",      0x01B25EE0u, "Normal retail title & game flow" },
    { "AppViewer",                "viewer",     0x01B27130u, "FromSoftware root dev launcher (Menu/Mission/Arena/Title)" },
    { "AcTestScene",              "actest",     0x01B25AC8u, "Direct AC Test combat scene (skip menus)" },
    { "SortieDebugSettingScene",  "debug",      0x01B2C978u, "FromSoftware live DbMenu (For PG/Graphics/QA/SPU/AC)" },
    { "ParamEditScene",           "param",      0x01B2C7E0u, "Live .dbp parameter editor" },
    { "FavoriteCustomDebugScene", "favdebug",   0x00000000u, "Favorite custom debug menu" },
    { "DbMenuViewer",             "dbmenu",     0x01B2A918u, "Debug menu viewer" },
    { "DbSceneTest",              "scenetest",  0x01B2A918u, "Debug scene test viewer" },
    { "MapViewer",                "map",        0x01B2EC80u, "Direct MapViewer (Story 00 default, no briefing toggle)" },
    { "MovieSelectScene",         "movies",     0x01B34968u, "Direct .pam FMV cutscene selector (21 disc movies)" },
    { "SfxViewerMenuScene",       "sfx",        0x01B342D0u, "Particle/SFX viewer" },
    { "ModelViewerMenuScene",     "models",     0x01B30E98u, "3D model viewer" },
    { "DbSoundTestScene",         "sound",      0x01B2B098u, "FMOD BGM/SE/voice sound test scene" },
    { "MenuResourceViewer",       "drb",        0x01B2EF38u, ".drb UI layout resource viewer" },
    { "DbBriefingViewer",         "briefing",   0x01B29BB0u, "Mission briefing viewer" },
    { "DbDebriefingViewer",       "debriefing", 0x01B2A140u, "Mission debriefing viewer" },
    { "TrialGameScene",           "trial",      0x00000000u, "Demo/trial mode game flow" },
    { "IntroMovieScene",          "intro",      0x00000000u, "Direct opening FMV scene" },
    { "CaptionMovieScene",        "caption",    0x00000000u, "Direct caption FMV scene" },
    { "EndingMovie1Scene",        "ending1",    0x00000000u, "Direct ending 1 FMV scene" },
    { "EndingMovie2Scene",        "ending2",    0x00000000u, "Direct ending 2 FMV scene" },
    { "EndingMovie3Scene",        "ending3",    0x00000000u, "Direct ending 3 FMV scene" },
    { "StaffRollScene",           "credits",    0x00000000u, "Staff credits roll" },
    { "PaintScene",               "paint",      0x00000000u, "Direct Workshop Paint scene" },
    { "AssembleScene",            "assemble",   0x00000000u, "Direct Workshop Assembly scene" },
    { "AssembleSceneForAcsis",    "assemacsis", 0x00000000u, "Direct ACSIS Assembly scene" },
    { "ShopScene",                "shop",       0x00000000u, "Direct Shop scene" },
    { "ShopSelectScene",          "shopselect", 0x00000000u, "Direct Shop Select scene" },
    { "ShopTopScene",             "shoptop",    0x00000000u, "Direct Shop Top scene" },
    { "GarageSelectScene",        "garage",     0x00000000u, "Direct Garage Select scene" },
    { "AcvOptionSceneManager",    "options",    0x00000000u, "Direct Options scene" },
    { "CoOpScene",                "coop",       0x00000000u, "Direct Co-op scene" },
    { "AcsisDesignScene",         "acsis",      0x00000000u, "Direct ACSIS Design scene" },
    { "DesignScene",              "design",     0x00000000u, "Direct AC Design scene" },
    { "MatchScene",               "match",      0x00000000u, "Direct Match/Lobby scene" },
    { "GarageCustom",             "gcustom",    0x00000000u, "Direct Garage Custom scene" },
};

/* Extra non-CreateScene sub-scene vtables recognized by telemetry */
struct SubSceneVtable {
    uint32_t    vtable;
    const char* name;
};
constexpr SubSceneVtable kSubSceneVtables[] = {
    { 0x01B30A40u, "MissionViewer" },
    { 0x01B274B8u, "ArenaViewer" },
    { 0x01B313A0u, "PolygViewer" },
    { 0x01B315B8u, "PolygViewerSub" },
    { 0x01B2C160u, "InGameDbgMenu" },
    { 0x01B2C280u, "ViewerDbgMenu" },
    { 0x01B2C868u, "FrameStep" },
};

/* Verified LIVE g_DebugSetting (0x01D12BCC) u32 flags with active retail v01.03 readers.
 * Write-only / stripped retail flags are intentionally omitted. */
constexpr DebugFlagSpec kDebugFlags[] = {
    { "inf_en",          0x000u, 1u,  0u, "Infinite EN (0x01D12BCC, 12 retail readers)" },
    { "inf_ammo",        0x004u, 1u,  0u, "Infinite Ammo (0x01D12BD0, 9 retail readers)" },
    { "no_hud",          0x008u, 1u,  0u, "Hide HUD / Photo Mode (0x01D12BD4, 12 retail readers)" },
    { "debug_ai",        0x014u, 1u,  0u, "Character AI debug flag (0x01D12BE0, 4 retail readers)" },
    { "no_mission_fail", 0x024u, 1u,  0u, "Disable mission win/fail conditions (0x01D12BF0)" },
    { "no_knockback",    0x030u, 1u,  0u, "Player no-knockback / no-stagger (0x01D12BFC)" },
    { "pacifist",        0x054u, 1u,  0u, "Enemies never attack (0x01D12C20)" },
    { "no_rumble",       0x078u, 1u,  0u, "Disable controller vibration (0x01D12C44)" },
    { "force_slowdown",  0x1E0u, 1u,  0u, "Enable forced frame-drop test (0x01D12DAC)" },
    { "slowdown_fps",    0x1E4u, 15u, 30u, "Target FPS for forced frame-drop test (0x01D12DB0)" },
    { "no_ingame_movie", 0x2A8u, 0u,  1u, "Disable in-game movies (0x01D12E74 = 0)" },
    { "no_hi_model",     0x2B0u, 1u,  0u, "Disable hi-res AC models (0x01D12E7C)" },
    { "lod_all_on",      0x33Cu, 1u,  0u, "Force all AC LOD ON (0x01D12F08)" },
    { "lod_all_off",     0x340u, 1u,  0u, "Force all AC LOD OFF (0x01D12F0C)" },
    { "wallkick_enemy",  0x398u, 1u,  0u, "Allow wall-kick off enemies (0x01D12F64)" },
    { "show_rating",     0x450u, 1u,  0u, "Display user rating overlay (0x01D1301C)" },
};

constexpr size_t kMaxInitSceneChars = 30u;

bool iequals_ascii(const char* a, const char* b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        const unsigned char ca = static_cast<unsigned char>(*a++);
        const unsigned char cb = static_cast<unsigned char>(*b++);
        if (std::tolower(ca) != std::tolower(cb)) return false;
    }
    return *a == '\0' && *b == '\0';
}

std::string trim_ascii(std::string_view sv)
{
    size_t b = 0;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

bool parse_u32_strict(const std::string& s, uint32_t& out)
{
    if (s.empty()) return false;
    char* end = nullptr;
    unsigned long v = std::strtoul(s.c_str(), &end, 0);
    if (!end || *end != '\0') return false;
    if (v > 0xFFFFFFFFul) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

float safe_json_float(float v)
{
    return std::isfinite(v) ? v : 0.0f;
}

} // namespace

const DebugSceneSpec* devtools_scene_table(size_t* out_count)
{
    if (out_count) *out_count = sizeof(kDebugScenes) / sizeof(kDebugScenes[0]);
    return kDebugScenes;
}

const DebugFlagSpec* devtools_flag_table(size_t* out_count)
{
    if (out_count) *out_count = sizeof(kDebugFlags) / sizeof(kDebugFlags[0]);
    return kDebugFlags;
}

const char* devtools_resolve_init_scene(const char* raw)
{
    if (!raw) return nullptr;
    const std::string trimmed = trim_ascii(raw);
    if (trimmed.empty()) return nullptr;
    for (const auto& sc : kDebugScenes) {
        if (iequals_ascii(trimmed.c_str(), sc.name) ||
            (sc.alias && sc.alias[0] && iequals_ascii(trimmed.c_str(), sc.alias))) {
            return (std::strlen(sc.name) <= kMaxInitSceneChars) ? sc.name : nullptr;
        }
    }
    /* Reject unknown scenes or strings exceeding the 30-char scratch buffer. */
    return nullptr;
}

const char* devtools_scene_name_for_vtable(uint32_t vtable_va)
{
    if (vtable_va == 0u) return "None";
    for (const auto& sc : kDebugScenes) {
        if (sc.vtable != 0u && sc.vtable == vtable_va) return sc.name;
    }
    for (const auto& sub : kSubSceneVtables) {
        if (sub.vtable == vtable_va) return sub.name;
    }
    return "Unknown";
}

const DebugFlagSpec* devtools_find_flag(const char* name)
{
    if (!name || !name[0]) return nullptr;
    for (const auto& f : kDebugFlags) {
        if (iequals_ascii(name, f.name)) return &f;
    }
    return nullptr;
}

std::vector<DebugFlagAssignment> devtools_parse_flag_list(
    const char* raw, std::vector<std::string>* out_unknown)
{
    std::vector<DebugFlagAssignment> out;
    if (!raw || !raw[0]) return out;
    const std::string s(raw);
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t sep = s.find_first_of(",;", pos);
        if (sep == std::string::npos) sep = s.size();
        const std::string tok = trim_ascii(std::string_view(s).substr(pos, sep - pos));
        pos = sep + 1;
        if (tok.empty()) continue;

        std::string key = tok;
        std::string val_str;
        bool has_val = false;
        const size_t eq = tok.find('=');
        if (eq != std::string::npos) {
            key = trim_ascii(std::string_view(tok).substr(0, eq));
            val_str = trim_ascii(std::string_view(tok).substr(eq + 1));
            has_val = true;
        }
        const DebugFlagSpec* spec = devtools_find_flag(key.c_str());
        if (!spec) {
            if (out_unknown) out_unknown->push_back(tok);
            continue;
        }
        uint32_t v = spec->enable_val;
        if (has_val) {
            if (iequals_ascii(val_str.c_str(), "on") || iequals_ascii(val_str.c_str(), "true")) {
                v = spec->enable_val;
            } else if (iequals_ascii(val_str.c_str(), "off") || iequals_ascii(val_str.c_str(), "false")) {
                v = spec->disable_val;
            } else if (!parse_u32_strict(val_str, v)) {
                if (out_unknown) out_unknown->push_back(tok);
                continue;
            }
        }
        out.push_back(DebugFlagAssignment{ spec, v });
    }
    return out;
}

DevCommand devtools_parse_command(const char* line)
{
    DevCommand cmd{};
    if (!line) return cmd;
    std::string s = trim_ascii(line);
    if (s.empty() || s[0] == '#') return cmd;

    std::vector<std::string> parts;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) break;
        size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
        parts.push_back(s.substr(i, j - i));
        i = j;
    }
    if (parts.empty()) return cmd;

    if (iequals_ascii(parts[0].c_str(), "flag") && parts.size() >= 2) {
        const DebugFlagSpec* spec = devtools_find_flag(parts[1].c_str());
        if (!spec) return cmd;
        uint32_t v = spec->enable_val;
        if (parts.size() >= 3) {
            if (iequals_ascii(parts[2].c_str(), "on") || iequals_ascii(parts[2].c_str(), "true")) {
                v = spec->enable_val;
            } else if (iequals_ascii(parts[2].c_str(), "off") || iequals_ascii(parts[2].c_str(), "false")) {
                v = spec->disable_val;
            } else if (!parse_u32_strict(parts[2], v)) {
                return cmd;
            }
        }
        cmd.kind = DevCommandKind::SetFlag;
        cmd.flag = spec;
        cmd.u32_arg = v;
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "clear_flags") || iequals_ascii(parts[0].c_str(), "clear")) {
        cmd.kind = DevCommandKind::ClearFlags;
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "pause")) {
        uint32_t on = 1u;
        if (parts.size() >= 2) {
            if (iequals_ascii(parts[1].c_str(), "off") || iequals_ascii(parts[1].c_str(), "false")) {
                on = 0u;
            } else if (iequals_ascii(parts[1].c_str(), "on") || iequals_ascii(parts[1].c_str(), "true")) {
                on = 1u;
            } else if (!parse_u32_strict(parts[1], on)) {
                return cmd;
            }
        }
        cmd.kind = DevCommandKind::Pause;
        cmd.u32_arg = on ? 1u : 0u;
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "step")) {
        uint32_t n = 1u;
        if (parts.size() >= 2 && (!parse_u32_strict(parts[1], n) || n == 0u)) {
            return cmd;
        }
        cmd.kind = DevCommandKind::Step;
        cmd.u32_arg = std::min(n, 600u);
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "fps60") && parts.size() >= 2) {
        uint32_t on = 0u;
        if (iequals_ascii(parts[1].c_str(), "on") || iequals_ascii(parts[1].c_str(), "true")) {
            on = 1u;
        } else if (iequals_ascii(parts[1].c_str(), "off") || iequals_ascii(parts[1].c_str(), "false")) {
            on = 0u;
        } else if (!parse_u32_strict(parts[1], on)) {
            return cmd;
        }
        cmd.kind = DevCommandKind::SetFps60;
        cmd.u32_arg = on ? 1u : 0u;
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "dump")) {
        cmd.kind = DevCommandKind::DumpTelemetry;
        return cmd;
    }
    return cmd;
}

bool devtools_gameplay_cheats_allowed(bool online_locked)
{
    return !online_locked;
}

std::string devtools_format_telemetry_json(const DevTelemetrySample& s)
{
    char buf[1024];
    const char* root_name  = devtools_scene_name_for_vtable(s.root_scene_vt);
    const char* child_name = devtools_scene_name_for_vtable(s.child_scene_vt);
    const char* sub_name   = devtools_scene_name_for_vtable(s.submenu_vt);
    std::snprintf(
        buf, sizeof(buf),
        "{\"flip\":%llu,\"ms\":%llu,\"fps\":%.2f,\"fps60\":%s,\"online_locked\":%s,\"paused\":%s,"
        "\"scene\":\"%s\",\"scene_vt\":\"0x%08X\",\"child\":\"%s\",\"child_vt\":\"0x%08X\","
        "\"submenu\":\"%s\",\"submenu_vt\":\"0x%08X\",\"flags_mask\":\"0x%X\","
        "\"move\":{\"ok\":%s,\"dt\":%.5f,\"vx\":%.3f,\"vy\":%.3f,\"vz\":%.3f,\"ay\":%.3f,"
        "\"cap\":%.3f,\"gscale\":%.3f,\"drag\":%.4f,\"extra_y\":%.3f,"
        "\"kick_frames\":%u,\"kick_max_vy\":%.3f,\"col_vclose\":%.2f},"
        "\"cam\":{\"ok\":%s,\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"fov\":%.2f,\"ar\":%.4f}}",
        static_cast<unsigned long long>(s.flip_gen),
        static_cast<unsigned long long>(s.mono_ms),
        safe_json_float(s.fps),
        s.fps60_active ? "true" : "false",
        s.online_locked ? "true" : "false",
        s.paused ? "true" : "false",
        root_name, s.root_scene_vt,
        child_name, s.child_scene_vt,
        sub_name, s.submenu_vt,
        s.active_flags_mask,
        s.has_move_ctrl ? "true" : "false",
        safe_json_float(s.dt),
        safe_json_float(s.vx),
        safe_json_float(s.vy),
        safe_json_float(s.vz),
        safe_json_float(s.ay),
        safe_json_float(s.vcap),
        safe_json_float(s.gscale),
        safe_json_float(s.drag),
        safe_json_float(s.extra_y),
        s.kick_frames,
        safe_json_float(s.kick_max_vy),
        safe_json_float(s.last_col_vclose),
        s.has_camera ? "true" : "false",
        safe_json_float(s.cam_x),
        safe_json_float(s.cam_y),
        safe_json_float(s.cam_z),
        safe_json_float(s.cam_fov_deg),
        safe_json_float(s.cam_aspect));
    return std::string(buf);
}

#ifndef ACV_DEVTOOLS_UNIT_TEST

namespace {

inline const overed::SkuDevtoolsTable& active_acv_devtools_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acv).devtools;
}

#define kAddrAppInstance     (active_acv_devtools_table().app_instance_ea)
#define kAddrDebugSetting    (active_acv_devtools_table().debug_setting_ea)
#define kAddrScrIsMenuDebug  (active_acv_devtools_table().scr_is_menu_debug_ea)
#define kInitSceneSlotPtr    (active_acv_devtools_table().init_scene_slot_ptr_ea)
#define kInitSceneOrigStr    (active_acv_devtools_table().init_scene_orig_str_ea)
#define kInitSceneScratchVa  (active_acv_devtools_table().init_scene_scratch_va)
#define kMapListPaths        (active_acv_devtools_table().map_list_paths)
#define kMissionListPaths    (active_acv_devtools_table().mission_list_paths)

constexpr size_t kNumFlags = sizeof(kDebugFlags) / sizeof(kDebugFlags[0]);

struct DevRuntimeState {
    std::mutex        mtx;
    std::atomic<bool> prework_done{false};
    std::atomic<bool> menu_debug_enabled{false};
    std::atomic<bool> telemetry_active{false};
    bool       baseline_captured = false;
    bool       cheats_applied = false;
    bool       paused = false;
    uint32_t   step_budget = 0u;

    uint32_t   baseline_vals[kNumFlags]{};
    bool       want_override[kNumFlags]{};
    uint32_t   want_vals[kNumFlags]{};

    std::string cmd_file_path;
    std::filesystem::file_time_type cmd_last_mtime{};
    bool        cmd_has_mtime = false;
    uint64_t    cmd_last_poll_ms = 0ull;

    std::string telemetry_path;
    std::FILE*  telemetry_fp = nullptr;
    uint64_t    telemetry_interval_ms = 250ull;
    uint64_t    telemetry_last_ms = 0ull;
    bool        telemetry_stderr = false;
    bool        force_dump_next = false;

    /* Live readings populated by game hooks */
    DevTelemetrySample live{};
};

DevRuntimeState g_dev{};

uint64_t dev_now_ms()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

bool valid_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xD0000000u && (ea & 3u) == 0u;
}

bool env_truthy(const char* name)
{
    const char* v = std::getenv(name);
    return v && v[0] && v[0] != '0' && !iequals_ascii(v, "false") && !iequals_ascii(v, "off");
}

// Fail-closed online anti-cheat lock: combines launcher fps_is_online_locked() with
// direct environment checks so CLI/headless launches bypassing acv_menu.cpp remain locked.
bool is_devtools_online_locked()
{
    if (fps_is_online_locked()) return true;
    if (env_truthy("PS3_NET_ONLINE") || env_truthy("PS3_RPCN_ENABLE") ||
        env_truthy("PS3_NET_SIGNIN") || env_truthy("PS3_NET_LAN")) return true;
    const char* nm = std::getenv("ACV_NET_MODE");
    if (nm && nm[0] && !iequals_ascii(nm, "offline")) return true;
    const char* rs = std::getenv("RPCN_SERVER");
    if (rs && rs[0]) return true;
    const char* ps = std::getenv("PSNR_SERVER");
    if (ps && ps[0]) return true;
    const char* ws = std::getenv("ACV_WORLD_SERVER");
    if (ws && ws[0]) return true;
    return false;
}

void hook_scr_is_menu_debug(ppu_context* ctx)
{
    const bool allow = !is_devtools_online_locked() &&
                       g_dev.menu_debug_enabled.load(std::memory_order_acquire);
    ctx->gpr[3] = allow ? 1ull : 0ull;
}

void apply_init_scene_override(bool online_locked)
{
    const char* raw = std::getenv("ACV_INIT_SCENE");
    if (!raw || !raw[0] || !vm_base) return;
    if (online_locked) {
        std::fprintf(stderr, "[acv-devtools] ACV_INIT_SCENE blocked in online session\n");
        return;
    }

    const char* resolved = devtools_resolve_init_scene(raw);
    if (!resolved && !env_truthy("ACV_DEV_ALLOW_RAW_SCENE")) {
        std::fprintf(stderr, "[acv-devtools] ACV_INIT_SCENE='%s' unrecognized (set ACV_DEV_ALLOW_RAW_SCENE=1 offline to force)\n",
                     raw);
        return;
    }
    const char* scene = resolved ? resolved : raw;
    const size_t n = std::strlen(scene);
    if (n == 0u || n > kMaxInitSceneChars) {
        std::fprintf(stderr, "[acv-devtools] ACV_INIT_SCENE='%s' exceeds %zu chars; ignored\n",
                     raw, kMaxInitSceneChars);
        return;
    }
    const uint32_t cur = vm_read32(kInitSceneSlotPtr);
    if (cur != kInitSceneOrigStr) return;

    uint8_t* dst = vm_base + kInitSceneScratchVa;
    for (size_t i = 0; i < n; ++i) {
        dst[i * 2u]      = 0u;
        dst[i * 2u + 1u] = static_cast<uint8_t>(scene[i]);
    }
    dst[n * 2u]      = 0u;
    dst[n * 2u + 1u] = 0u;
    vm_write32(kInitSceneSlotPtr, kInitSceneScratchVa);
    std::printf("[acv-devtools] ACV_INIT_SCENE override -> '%s'%s\n",
                scene, resolved ? "" : " (raw/unverified)");
    std::fflush(stdout);
}

void apply_viewer_ini_redirects(bool online_locked)
{
    if (!env_truthy("ACV_DEV_VIEWER_INI") || !vm_base) return;
    if (online_locked) {
        std::fprintf(stderr, "[acv-devtools] ACV_DEV_VIEWER_INI blocked in online session\n");
        return;
    }
    static const char kOrigMap[]     = "viewer:/MapList.ini";
    static const char kNewMap[]      = "/app_home/map.ini";
    static const char kOrigMission[] = "viewer:/missionlist.ini";
    static const char kNewMission[]  = "/app_home/missions.ini";
    int patched = 0;
    for (uint32_t va : kMapListPaths) {
        char* p = reinterpret_cast<char*>(vm_base + va);
        if (std::memcmp(p, kOrigMap, sizeof(kOrigMap)) == 0) {
            std::memcpy(p, kNewMap, sizeof(kNewMap));
            ++patched;
        }
    }
    for (uint32_t va : kMissionListPaths) {
        char* p = reinterpret_cast<char*>(vm_base + va);
        if (std::memcmp(p, kOrigMission, sizeof(kOrigMission)) == 0) {
            std::memcpy(p, kNewMission, sizeof(kNewMission));
            ++patched;
        }
    }
    if (patched > 0) {
        std::printf("[acv-devtools] redirected %d viewer:/*.ini paths -> /app_home/{map,missions}.ini\n",
                    patched);
        std::fflush(stdout);
    }
}

void sync_debug_flags_locked(bool online_locked)
{
    if (!vm_base) return;
    const uint32_t app_ptr = vm_read32(kAddrAppInstance);
    if (!valid_ptr(app_ptr)) return;

    if (!g_dev.baseline_captured) {
        for (size_t i = 0; i < kNumFlags; ++i) {
            g_dev.baseline_vals[i] = vm_read32(kAddrDebugSetting + kDebugFlags[i].offset);
        }
        g_dev.baseline_captured = true;
    }

    if (!devtools_gameplay_cheats_allowed(online_locked)) {
        if (g_dev.cheats_applied) {
            for (size_t i = 0; i < kNumFlags; ++i) {
                if (g_dev.want_override[i]) {
                    vm_write32(kAddrDebugSetting + kDebugFlags[i].offset, g_dev.baseline_vals[i]);
                }
            }
            g_dev.cheats_applied = false;
            g_dev.paused = false;
            g_dev.step_budget = 0u;
            std::fprintf(stderr, "[acv-devtools] online play active: reverted all g_DebugSetting overrides\n");
        }
        return;
    }

    bool any = false;
    for (size_t i = 0; i < kNumFlags; ++i) {
        if (!g_dev.want_override[i]) continue;
        any = true;
        const uint32_t ea = kAddrDebugSetting + kDebugFlags[i].offset;
        if (vm_read32(ea) != g_dev.want_vals[i]) {
            vm_write32(ea, g_dev.want_vals[i]);
        }
    }
    g_dev.cheats_applied = any;
}

void poll_cmd_file_locked(uint64_t now_ms, bool online_locked)
{
    if (g_dev.cmd_file_path.empty()) return;
    if (now_ms - g_dev.cmd_last_poll_ms < 80ull) return;
    g_dev.cmd_last_poll_ms = now_ms;

    std::error_code ec;
    const auto mt = std::filesystem::last_write_time(g_dev.cmd_file_path, ec);
    if (ec) return;
    if (g_dev.cmd_has_mtime && mt == g_dev.cmd_last_mtime) return;
    g_dev.cmd_last_mtime = mt;
    g_dev.cmd_has_mtime = true;

    std::ifstream in(g_dev.cmd_file_path);
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        const DevCommand cmd = devtools_parse_command(line.c_str());
        switch (cmd.kind) {
        case DevCommandKind::SetFlag: {
            if (!cmd.flag || !devtools_gameplay_cheats_allowed(online_locked)) break;
            const size_t idx = static_cast<size_t>(cmd.flag - kDebugFlags);
            if (idx < kNumFlags) {
                g_dev.want_override[idx] = true;
                g_dev.want_vals[idx] = cmd.u32_arg;
                std::printf("[acv-devtools] cmd: flag %s = %u\n", cmd.flag->name, cmd.u32_arg);
            }
            break;
        }
        case DevCommandKind::ClearFlags:
            for (size_t i = 0; i < kNumFlags; ++i) {
                if (g_dev.want_override[i] && g_dev.baseline_captured && vm_base) {
                    vm_write32(kAddrDebugSetting + kDebugFlags[i].offset, g_dev.baseline_vals[i]);
                }
                g_dev.want_override[i] = false;
            }
            g_dev.cheats_applied = false;
            std::printf("[acv-devtools] cmd: cleared all g_DebugSetting flags\n");
            break;
        case DevCommandKind::Pause:
            if (devtools_gameplay_cheats_allowed(online_locked)) {
                g_dev.paused = (cmd.u32_arg != 0u);
                if (!g_dev.paused) g_dev.step_budget = 0u;
                std::printf("[acv-devtools] cmd: pause = %d\n", g_dev.paused ? 1 : 0);
            }
            break;
        case DevCommandKind::Step:
            if (devtools_gameplay_cheats_allowed(online_locked)) {
                g_dev.paused = true;
                g_dev.step_budget += cmd.u32_arg;
                std::printf("[acv-devtools] cmd: step +%u frames\n", cmd.u32_arg);
            }
            break;
        case DevCommandKind::SetFps60:
            if (devtools_gameplay_cheats_allowed(online_locked)) {
                fps_set_60fps(cmd.u32_arg != 0u);
                std::printf("[acv-devtools] cmd: fps60 = %u\n", cmd.u32_arg);
            }
            break;
        case DevCommandKind::DumpTelemetry:
            g_dev.force_dump_next = true;
            break;
        case DevCommandKind::Invalid:
            break;
        }
    }
    std::fflush(stdout);
}

void read_active_scene_vtables(uint32_t& root_vt, uint32_t& child_vt, uint32_t& sub_vt)
{
    root_vt = child_vt = sub_vt = 0u;
    if (!vm_base) return;
    const uint32_t app_ptr = vm_read32(kAddrAppInstance);
    if (!valid_ptr(app_ptr)) return;
    const uint32_t sm_ptr = vm_read32(app_ptr + 0x3Cu);
    if (!valid_ptr(sm_ptr)) return;
    const uint32_t root_ptr = vm_read32(sm_ptr + 0x10u);
    if (!valid_ptr(root_ptr)) return;
    root_vt = vm_read32(root_ptr);
    const uint32_t child_ptr = vm_read32(root_ptr + 0x28u);
    if (valid_ptr(child_ptr)) child_vt = vm_read32(child_ptr);
    const uint32_t sub_ptr = vm_read32(root_ptr + 0x2Cu);
    if (valid_ptr(sub_ptr)) sub_vt = vm_read32(sub_ptr);
}

} // namespace

void devtools_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acv);
    if (!sku.hooks_ready || kAddrScrIsMenuDebug == 0u) return;
    if (env_truthy("ACV_MENU_DEBUG")) {
        g_dev.menu_debug_enabled.store(true, std::memory_order_release);
        ppu_register_function(kAddrScrIsMenuDebug, hook_scr_is_menu_debug);
        std::printf("[acv-devtools] ACV_MENU_DEBUG=1 armed (Scr_IsMenuDebug @ 0x%08X; offline only)\n",
                    kAddrScrIsMenuDebug);
        std::fflush(stdout);
    }
}

void devtools_prework()
{
    std::lock_guard<std::mutex> lk(g_dev.mtx);
    if (g_dev.prework_done.load(std::memory_order_acquire)) return;
    g_dev.prework_done.store(true, std::memory_order_release);

    const bool online_locked = is_devtools_online_locked();
    apply_init_scene_override(online_locked);
    apply_viewer_ini_redirects(online_locked);

    if (const char* flags_env = std::getenv("ACV_DEBUG_FLAGS"); flags_env && flags_env[0]) {
        std::vector<std::string> unknown;
        const auto parsed = devtools_parse_flag_list(flags_env, &unknown);
        for (const auto& a : parsed) {
            if (!a.spec) continue;
            const size_t idx = static_cast<size_t>(a.spec - kDebugFlags);
            if (idx < kNumFlags) {
                g_dev.want_override[idx] = true;
                g_dev.want_vals[idx] = a.value;
            }
        }
        if (!parsed.empty()) {
            std::printf("[acv-devtools] queued %zu g_DebugSetting flag(s) (applied offline after boot)\n",
                        parsed.size());
        }
        for (const auto& u : unknown) {
            std::fprintf(stderr, "[acv-devtools] unknown/invalid ACV_DEBUG_FLAGS entry: '%s'\n", u.c_str());
        }
        std::fflush(stdout);
    }

    if (const char* cmd_env = std::getenv("ACV_DEV_CMD_FILE"); cmd_env && cmd_env[0]) {
        g_dev.cmd_file_path = cmd_env;
        std::printf("[acv-devtools] live command file: %s\n", g_dev.cmd_file_path.c_str());
        std::fflush(stdout);
    }

    if (env_truthy("ACV_DEV_PAUSE")) {
        g_dev.paused = true;
    }

    if (const char* tel_env = std::getenv("ACV_TELEMETRY_LOG"); tel_env && tel_env[0]) {
        g_dev.telemetry_path = tel_env;
        g_dev.telemetry_fp = std::fopen(tel_env, "w");
        if (g_dev.telemetry_fp) {
            g_dev.telemetry_active.store(true, std::memory_order_release);
            std::printf("[acv-devtools] JSONL telemetry log -> %s\n", tel_env);
        } else {
            std::fprintf(stderr, "[acv-devtools] failed to open ACV_TELEMETRY_LOG='%s'\n", tel_env);
        }
        std::fflush(stdout);
    }
    if (env_truthy("ACV_TELEMETRY_STDERR")) {
        g_dev.telemetry_stderr = true;
        g_dev.telemetry_active.store(true, std::memory_order_release);
    }
    if (const char* iv_env = std::getenv("ACV_TELEMETRY_MS"); iv_env && iv_env[0]) {
        uint32_t ms = 0u;
        if (parse_u32_strict(iv_env, ms)) {
            g_dev.telemetry_interval_ms = static_cast<uint64_t>(std::clamp(ms, 16u, 10000u));
        }
    }
    sortie_telemetry_init_from_env(SortieTitleId::Acv, online_locked,
                                   static_cast<uint32_t>(fps_get_target_vblank_mhz()));
    if (sortie_telemetry_env_active()) {
        g_dev.telemetry_active.store(true, std::memory_order_release);
    }
}

void devtools_on_flip(bool online_locked, bool fps60_active, float measured_fps, uint64_t flip_gen)
{
    /* Fast exit when no devtools features are active. */
    if (!g_dev.prework_done.load(std::memory_order_acquire)) return;

    online_locked = online_locked || is_devtools_online_locked();
    const uint64_t now = dev_now_ms();
    bool should_sleep_pause = false;
    std::string emit_json;

    {
        std::lock_guard<std::mutex> lk(g_dev.mtx);
        poll_cmd_file_locked(now, online_locked);
        sync_debug_flags_locked(online_locked);

        if (g_dev.paused && devtools_gameplay_cheats_allowed(online_locked)) {
            if (g_dev.step_budget > 0u) {
                --g_dev.step_budget;
            } else {
                should_sleep_pause = true;
            }
        }

        if (sortie_telemetry_env_active()) {
            uint32_t rvt = 0u, cvt = 0u, svt = 0u;
            read_active_scene_vtables(rvt, cvt, svt);
            float lpos[3] = { 0.0f, 0.0f, 0.0f };
            bool have_pos = false;
            if (g_dev.live.has_move_ctrl && vm_base && valid_ptr(g_dev.live.move_ctrl_va)) {
                const uint32_t b0 = vm_read32(g_dev.live.move_ctrl_va + 0x230u);
                const uint32_t b1 = vm_read32(g_dev.live.move_ctrl_va + 0x234u);
                const uint32_t b2 = vm_read32(g_dev.live.move_ctrl_va + 0x238u);
                std::memcpy(&lpos[0], &b0, 4);
                std::memcpy(&lpos[1], &b1, 4);
                std::memcpy(&lpos[2], &b2, 4);
                have_pos = true;
            }
            const float lvel[3] = { g_dev.live.vx, g_dev.live.vy, g_dev.live.vz };
            const float cpos[3] = { g_dev.live.cam_x, g_dev.live.cam_y, g_dev.live.cam_z };
            sortie_telemetry_record_live_flip(
                flip_gen, now * 1000ull,
                g_dev.live.dt > 0.0f ? g_dev.live.dt : (measured_fps > 1.0f ? 1.0f / measured_fps : 1.0f / 60.0f),
                cvt ? cvt : rvt,
                have_pos, g_dev.live.move_ctrl_va, lpos, lvel,
                g_dev.live.has_camera, cpos, g_dev.live.cam_fov_deg, g_dev.live.cam_aspect,
                g_dev.live.last_col_vclose, g_dev.live.kick_frames);
        }

        const bool want_log = (g_dev.telemetry_fp != nullptr) || g_dev.telemetry_stderr;
        if (want_log && (g_dev.force_dump_next || (now - g_dev.telemetry_last_ms) >= g_dev.telemetry_interval_ms)) {
            g_dev.telemetry_last_ms = now;
            g_dev.force_dump_next = false;

            DevTelemetrySample s = g_dev.live;
            s.flip_gen = flip_gen;
            s.mono_ms = now;
            s.fps = measured_fps;
            s.fps60_active = fps60_active;
            s.online_locked = online_locked;
            s.paused = g_dev.paused;
            read_active_scene_vtables(s.root_scene_vt, s.child_scene_vt, s.submenu_vt);

            uint32_t mask = 0u;
            if (vm_base && g_dev.baseline_captured) {
                for (size_t i = 0; i < kNumFlags && i < 32u; ++i) {
                    if (vm_read32(kAddrDebugSetting + kDebugFlags[i].offset) == kDebugFlags[i].enable_val) {
                        mask |= (1u << static_cast<unsigned>(i));
                    }
                }
            }
            s.active_flags_mask = mask;
            emit_json = devtools_format_telemetry_json(s);
            if (g_dev.telemetry_fp) {
                std::fprintf(g_dev.telemetry_fp, "%s\n", emit_json.c_str());
                std::fflush(g_dev.telemetry_fp);
            }
        }
    }

    if (!emit_json.empty() && g_dev.telemetry_stderr) {
        std::fprintf(stderr, "[acv-telemetry] %s\n", emit_json.c_str());
    }

    /* Host-side frame-step pause loop (offline only; polls live cmd file to resume/step). */
    while (should_sleep_pause) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const bool now_online = is_devtools_online_locked();
        std::lock_guard<std::mutex> lk(g_dev.mtx);
        poll_cmd_file_locked(dev_now_ms(), now_online);
        sync_debug_flags_locked(now_online);
        if (!g_dev.paused || !devtools_gameplay_cheats_allowed(now_online)) {
            break;
        }
        if (g_dev.step_budget > 0u) {
            --g_dev.step_budget;
            break;
        }
    }
}

void devtools_record_move_ctrl(uint32_t ctrl_va, float dt, float vx, float vy, float vz,
                               float ay, float vcap, float gscale, float drag, float extra_y)
{
    if (!g_dev.telemetry_active.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_dev.mtx);
    g_dev.live.has_move_ctrl = true;
    g_dev.live.move_ctrl_va = ctrl_va;
    g_dev.live.dt = dt;
    g_dev.live.vx = vx;
    g_dev.live.vy = vy;
    g_dev.live.vz = vz;
    g_dev.live.ay = ay;
    g_dev.live.vcap = vcap;
    g_dev.live.gscale = gscale;
    g_dev.live.drag = drag;
    g_dev.live.extra_y = extra_y;
}

void devtools_record_kick(uint32_t ctrl_va, float dt, float vx, float vy, float vz,
                          float ay, float vcap, float gscale, float drag, float extra_y)
{
    if (!g_dev.telemetry_active.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_dev.mtx);
    g_dev.live.has_move_ctrl = true;
    g_dev.live.move_ctrl_va = ctrl_va;
    g_dev.live.dt = dt;
    g_dev.live.vx = vx;
    g_dev.live.vy = vy;
    g_dev.live.vz = vz;
    g_dev.live.ay = ay;
    g_dev.live.vcap = vcap;
    g_dev.live.gscale = gscale;
    g_dev.live.drag = drag;
    g_dev.live.extra_y = extra_y;
    g_dev.live.kick_frames++;
    if (std::isfinite(vy) && vy > g_dev.live.kick_max_vy) {
        g_dev.live.kick_max_vy = vy;
    }
}

void devtools_record_body_col(float v_close_kmh)
{
    if (!g_dev.telemetry_active.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_dev.mtx);
    g_dev.live.last_col_vclose = v_close_kmh;
}

void devtools_record_camera(float x, float y, float z, float fov_deg, float aspect)
{
    if (!g_dev.telemetry_active.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_dev.mtx);
    g_dev.live.has_camera = true;
    g_dev.live.cam_x = x;
    g_dev.live.cam_y = y;
    g_dev.live.cam_z = z;
    g_dev.live.cam_fov_deg = fov_deg;
    g_dev.live.cam_aspect = aspect;
}

#else /* ACV_DEVTOOLS_UNIT_TEST */

void devtools_install_hooks() {}
void devtools_prework() {}
void devtools_on_flip(bool, bool, float, uint64_t) {}
void devtools_record_move_ctrl(uint32_t, float, float, float, float, float, float, float, float, float) {}
void devtools_record_kick(uint32_t, float, float, float, float, float, float, float, float, float) {}
void devtools_record_body_col(float) {}
void devtools_record_camera(float, float, float, float, float) {}

#endif /* ACV_DEVTOOLS_UNIT_TEST */

} // namespace acv

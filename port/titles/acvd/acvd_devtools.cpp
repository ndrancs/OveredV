/* acvd_devtools.cpp: Clean-room opt-in offline developer debug & testing tooling
 * for Armored Core: Verdict Day (BLUS31194 v01.02). */
#include "acvd_devtools.h"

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
#include <string_view>
#include <thread>

#if !defined(ACVD_DEVTOOLS_UNIT_TEST) && defined(PS3_GAME_SPLIT)
#  include "ps3emu/ppu_lift.h"
#  include "vm.h"
#  include "acv_fps.h"
#  include "acv_sortie_telemetry.h"
extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}
#endif

namespace acvd {

namespace {

/* Verified BLUS31194 v01.02 retail scene factory table (AppSceneContext::CreateScene @ 0x006E5070).
 * Note: DataImportScene was removed from CreateScene in BLUS31194 (returns NULL). */
constexpr acv::DebugSceneSpec kDebugScenes[] = {
    { "ACVGameScene",             "title",      0x01C9CE50u, "Normal retail title & game flow" },
    { "AppViewer",                "viewer",     0x01C9E200u, "FromSoftware root dev launcher (Menu/Mission/Arena/Title)" },
    { "AcTestScene",              "actest",     0x00000000u, "Direct AC Test combat scene (skip menus)" },
    { "SortieDebugSettingScene",  "debug",      0x01CA12C0u, "FromSoftware live DbMenu (For PG/Graphics/QA/SPU/AC)" },
    { "ParamEditScene",           "param",      0x01CA1230u, "Live .dbp parameter editor" },
    { "FavoriteCustomDebugScene", "favdebug",   0x01CA11A0u, "Favorite custom debug menu" },
    { "DbMenuViewer",             "dbmenu",     0x01CA0700u, "Debug menu viewer" },
    { "DbSceneTest",              "scenetest",  0x01CA0700u, "Debug scene test viewer" },
    { "MapViewer",                "map",        0x00000000u, "Direct MapViewer" },
    { "MovieSelectScene",         "movies",     0x01CA6F50u, "Direct .pam FMV cutscene selector" },
    { "SfxViewerMenuScene",       "sfx",        0x01CA67C0u, "Particle/SFX viewer" },
    { "ModelViewerMenuScene",     "models",     0x01CA5258u, "3D model viewer" },
    { "DbSoundTestScene",         "sound",      0x01CA09F8u, "FMOD BGM/SE/voice sound test scene" },
    { "MenuResourceViewer",       "drb",        0x01CA34F8u, ".drb UI layout resource viewer" },
    { "DbBriefingViewer",         "briefing",   0x00000000u, "Mission briefing viewer" },
    { "DbDebriefingViewer",       "debriefing", 0x00000000u, "Mission debriefing viewer" },
    { "PaintScene",               "paint",      0x00000000u, "Direct Workshop Paint scene" },
    { "AssembleScene",            "assemble",   0x00000000u, "Direct Workshop Assembly scene" },
    { "ShopScene",                "shop",       0x00000000u, "Direct Shop scene" },
    { "GarageSelectScene",        "garage",     0x00000000u, "Direct Garage Select scene" },
    { "AcvOptionSceneManager",    "options",    0x00000000u, "Direct Options scene" },
    { "DesignScene",              "design",     0x00000000u, "Direct AC Design scene" },
    { "GarageCustom",             "gcustom",    0x00000000u, "Direct Garage Custom scene" },
};

/* Verified LIVE g_DebugSetting (0x01DF5670) u32 flags with active BLUS31194 v01.02 readers.
 * Offsets match ACV through +0x264, shift +0x8 at +0x274..+0x44C, and +0xC at +0x45C. */
constexpr acv::DebugFlagSpec kDebugFlags[] = {
    { "inf_en",            0x000u, 1u, 0u, "Infinite EN (0x01DF5670, 7 retail readers)" },
    { "inf_ammo",          0x004u, 1u, 0u, "Infinite Ammo (0x01DF5674, 6 retail readers)" },
    { "no_hud",            0x008u, 1u, 0u, "Hide HUD / Photo Mode (0x01DF5678, 8 retail readers)" },
    { "debug_ai",          0x014u, 1u, 0u, "Character/UNAC AI debug flag (0x01DF5684, 3 retail readers)" },
    { "no_mission_fail",   0x024u, 1u, 0u, "Disable mission win/fail conditions (0x01DF5694)" },
    { "no_knockback",      0x030u, 1u, 0u, "Player no-knockback / no-stagger (0x01DF56A0)" },
    { "pacifist",          0x054u, 1u, 0u, "Enemies never attack (0x01DF56C4)" },
    { "no_rumble",         0x078u, 1u, 0u, "Disable controller vibration (0x01DF56E8)" },
    { "player_invincible", 0x14Cu, 1u, 0u, "Player invincibility (0x01DF57BC)" },
    { "no_ingame_movie",   0x2B0u, 0u, 1u, "Disable in-game movies (0x01DF5920 = 0)" },
    { "no_hi_model",       0x2B8u, 1u, 0u, "Disable hi-res AC models (0x01DF5928)" },
    { "lod_all_on",        0x344u, 1u, 0u, "Force all AC LOD ON (0x01DF59B4)" },
    { "lod_all_off",       0x348u, 1u, 0u, "Force all AC LOD OFF (0x01DF59B8)" },
    { "wallkick_enemy",    0x3A0u, 1u, 0u, "Allow wall-kick off enemies (0x01DF5A10)" },
    { "show_rating",       0x45Cu, 1u, 0u, "Display user rating overlay (0x01DF5ACC)" },
    { "enemy_invincible",  0x498u, 1u, 0u, "Enemy invincibility for damage/weapon testing (0x01DF5B08)" },
};

constexpr size_t kMaxInitSceneChars = 30u;

bool iequals_ascii(const char* a, const char* b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a++)) !=
            std::tolower(static_cast<unsigned char>(*b++))) {
            return false;
        }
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
    if (!end || *end != '\0' || v > 0xFFFFFFFFul) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

float safe_json_float(float v)
{
    return std::isfinite(v) ? v : 0.0f;
}

} // namespace

const acv::DebugSceneSpec* devtools_scene_table(size_t* out_count)
{
    if (out_count) *out_count = sizeof(kDebugScenes) / sizeof(kDebugScenes[0]);
    return kDebugScenes;
}

const acv::DebugFlagSpec* devtools_flag_table(size_t* out_count)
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
    return nullptr;
}

const char* devtools_scene_name_for_vtable(uint32_t vtable_va)
{
    if (vtable_va == 0u) return "None";
    for (const auto& sc : kDebugScenes) {
        if (sc.vtable != 0u && sc.vtable == vtable_va) return sc.name;
    }
    return "Unknown";
}

const acv::DebugFlagSpec* devtools_find_flag(const char* name)
{
    if (!name || !name[0]) return nullptr;
    for (const auto& f : kDebugFlags) {
        if (iequals_ascii(name, f.name)) return &f;
    }
    return nullptr;
}

std::vector<acv::DebugFlagAssignment> devtools_parse_flag_list(
    const char* raw, std::vector<std::string>* out_unknown)
{
    std::vector<acv::DebugFlagAssignment> out;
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
        const acv::DebugFlagSpec* spec = devtools_find_flag(key.c_str());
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
        out.push_back(acv::DebugFlagAssignment{ spec, v });
    }
    return out;
}

acv::DevCommand devtools_parse_command(const char* line)
{
    acv::DevCommand cmd{};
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
        const acv::DebugFlagSpec* spec = devtools_find_flag(parts[1].c_str());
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
        cmd.kind = acv::DevCommandKind::SetFlag;
        cmd.flag = spec;
        cmd.u32_arg = v;
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "clear_flags") || iequals_ascii(parts[0].c_str(), "clear")) {
        cmd.kind = acv::DevCommandKind::ClearFlags;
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
        cmd.kind = acv::DevCommandKind::Pause;
        cmd.u32_arg = on ? 1u : 0u;
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "step")) {
        uint32_t n = 1u;
        if (parts.size() >= 2 && (!parse_u32_strict(parts[1], n) || n == 0u)) return cmd;
        cmd.kind = acv::DevCommandKind::Step;
        cmd.u32_arg = std::min(n, 600u);
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "fps60") && parts.size() >= 2) {
        uint32_t on = 0u;
        if (iequals_ascii(parts[1].c_str(), "on") || iequals_ascii(parts[1].c_str(), "true")) on = 1u;
        else if (iequals_ascii(parts[1].c_str(), "off") || iequals_ascii(parts[1].c_str(), "false")) on = 0u;
        else if (!parse_u32_strict(parts[1], on)) return cmd;
        cmd.kind = acv::DevCommandKind::SetFps60;
        cmd.u32_arg = on ? 1u : 0u;
        return cmd;
    }
    if (iequals_ascii(parts[0].c_str(), "dump")) {
        cmd.kind = acv::DevCommandKind::DumpTelemetry;
        return cmd;
    }
    return cmd;
}

std::string devtools_format_telemetry_json(const acv::DevTelemetrySample& s)
{
    char buf[1024];
    const char* root_name  = devtools_scene_name_for_vtable(s.root_scene_vt);
    const char* child_name = devtools_scene_name_for_vtable(s.child_scene_vt);
    const char* sub_name   = devtools_scene_name_for_vtable(s.submenu_vt);
    std::snprintf(
        buf, sizeof(buf),
        "{\"title\":\"acvd\",\"flip\":%llu,\"ms\":%llu,\"fps\":%.2f,\"fps60\":%s,"
        "\"online_locked\":%s,\"paused\":%s,"
        "\"scene\":\"%s\",\"scene_vt\":\"0x%08X\",\"child\":\"%s\",\"child_vt\":\"0x%08X\","
        "\"submenu\":\"%s\",\"submenu_vt\":\"0x%08X\",\"flags_mask\":\"0x%X\","
        "\"move\":{\"ok\":%s,\"dt\":%.5f,\"vx\":%.3f,\"vy\":%.3f,\"vz\":%.3f,\"ay\":%.3f,"
        "\"cap\":%.3f,\"gscale\":%.3f,\"drag\":%.4f,\"extra_y\":%.3f},"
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
        s.has_camera ? "true" : "false",
        safe_json_float(s.cam_x),
        safe_json_float(s.cam_y),
        safe_json_float(s.cam_z),
        safe_json_float(s.cam_fov_deg),
        safe_json_float(s.cam_aspect));
    return std::string(buf);
}

#if !defined(ACVD_DEVTOOLS_UNIT_TEST) && defined(PS3_GAME_SPLIT)

namespace {

constexpr uint32_t kAddrAppInstance         = 0x01F72A5Cu; /* AppMenuSystem* */
constexpr uint32_t kAddrDebugSetting        = 0x01DF5670u; /* g_DebugSetting */

/* Scr_IsMenuDebug: OPD 0x01D4BB00 (sole ref TOC 0x01DBC650) points to ICF-shared
 * `return 0;` stub 0x002E3718. Redirect ONLY OPD 0x01D4BB00 -> synthetic HLE EA
 * inside devtools_prework() (once ppu_hle_inject_base is finalized) so the 1,000+
 * unrelated OPDs sharing 0x002E3718 remain completely untouched. */
constexpr uint32_t kAddrScrIsMenuDebugOpd   = 0x01D4BB00u;
constexpr uint32_t kAddrScrIsMenuDebugStub  = 0x002E3718u;
constexpr uint32_t kSynthScrIsMenuDebugOff  = 0x71000u;

/* AppSceneContext::CreateInitScene (0x006E67B8) literal-pool override:
 * 96 zero bytes at 0x01B89520 inside .rodata tail padding (0 references in EBOOT.elf). */
constexpr uint32_t kInitSceneSlotPtr        = 0x01DB8E98u;
constexpr uint32_t kInitSceneOrigStr        = 0x01AB1510u;
constexpr uint32_t kInitSceneScratchVa      = 0x01B89520u;

/* Verified .rodata addresses of viewer:/missionlist.ini in BLUS31194 v01.02 */
constexpr uint32_t kMissionListPaths[] = {
    0x01AB5558u, 0x01AB90D0u, 0x01ABA500u,
};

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

    acv::DevTelemetrySample live{};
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
    if (acv::fps_is_online_locked()) return true;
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
        std::fprintf(stderr, "[acvd-devtools] ACV_INIT_SCENE blocked in online session\n");
        return;
    }

    const char* resolved = devtools_resolve_init_scene(raw);
    if (!resolved && !env_truthy("ACV_DEV_ALLOW_RAW_SCENE")) {
        std::fprintf(stderr, "[acvd-devtools] ACV_INIT_SCENE='%s' unrecognized (set ACV_DEV_ALLOW_RAW_SCENE=1 offline to force)\n",
                     raw);
        return;
    }
    const char* scene = resolved ? resolved : raw;
    const size_t n = std::strlen(scene);
    if (n == 0u || n > kMaxInitSceneChars) {
        std::fprintf(stderr, "[acvd-devtools] ACV_INIT_SCENE='%s' exceeds %zu chars; ignored\n",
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
    std::printf("[acvd-devtools] ACV_INIT_SCENE override -> '%s'%s\n",
                scene, resolved ? "" : " (raw/unverified)");
    std::fflush(stdout);
}

void apply_viewer_ini_redirects(bool online_locked)
{
    if (!env_truthy("ACV_DEV_VIEWER_INI") || !vm_base) return;
    if (online_locked) {
        std::fprintf(stderr, "[acvd-devtools] ACV_DEV_VIEWER_INI blocked in online session\n");
        return;
    }
    static const char kOrigMission[] = "viewer:/missionlist.ini";
    static const char kNewMission[]  = "/app_home/missions.ini";
    int patched = 0;
    for (uint32_t va : kMissionListPaths) {
        char* p = reinterpret_cast<char*>(vm_base + va);
        if (std::memcmp(p, kOrigMission, sizeof(kOrigMission)) == 0) {
            std::memcpy(p, kNewMission, sizeof(kNewMission));
            ++patched;
        }
    }
    if (patched > 0) {
        std::printf("[acvd-devtools] redirected %d viewer:/missionlist.ini paths -> /app_home/missions.ini\n",
                    patched);
        std::fflush(stdout);
    }
}

void apply_menu_debug_opd_patch(bool online_locked)
{
    if (!g_dev.menu_debug_enabled.load(std::memory_order_acquire) || !vm_base) return;
    if (online_locked) {
        std::fprintf(stderr, "[acvd-devtools] ACV_MENU_DEBUG OPD patch blocked in online session\n");
        return;
    }
    const uint32_t cur_fn = vm_read32(kAddrScrIsMenuDebugOpd);
    if (cur_fn == kAddrScrIsMenuDebugStub) {
        const uint32_t synth_ea = VM_HLE_INJECT_BASE + kSynthScrIsMenuDebugOff;
        ppu_register_function(synth_ea, hook_scr_is_menu_debug);
        vm_write32(kAddrScrIsMenuDebugOpd, synth_ea);
        std::printf("[acvd-devtools] redirected Scr_IsMenuDebug OPD 0x%08X -> 0x%08X (offline only)\n",
                    kAddrScrIsMenuDebugOpd, synth_ea);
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

    if (!acv::devtools_gameplay_cheats_allowed(online_locked)) {
        if (g_dev.cheats_applied) {
            for (size_t i = 0; i < kNumFlags; ++i) {
                if (g_dev.want_override[i]) {
                    vm_write32(kAddrDebugSetting + kDebugFlags[i].offset, g_dev.baseline_vals[i]);
                }
            }
            g_dev.cheats_applied = false;
            g_dev.paused = false;
            g_dev.step_budget = 0u;
            std::fprintf(stderr, "[acvd-devtools] online lock active: reverted all g_DebugSetting overrides\n");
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
        const acv::DevCommand cmd = devtools_parse_command(line.c_str());
        switch (cmd.kind) {
        case acv::DevCommandKind::SetFlag: {
            if (!cmd.flag || !acv::devtools_gameplay_cheats_allowed(online_locked)) break;
            const size_t idx = static_cast<size_t>(cmd.flag - kDebugFlags);
            if (idx < kNumFlags) {
                g_dev.want_override[idx] = true;
                g_dev.want_vals[idx] = cmd.u32_arg;
                std::printf("[acvd-devtools] cmd: flag %s = %u\n", cmd.flag->name, cmd.u32_arg);
            }
            break;
        }
        case acv::DevCommandKind::ClearFlags:
            for (size_t i = 0; i < kNumFlags; ++i) {
                if (g_dev.want_override[i] && g_dev.baseline_captured && vm_base) {
                    vm_write32(kAddrDebugSetting + kDebugFlags[i].offset, g_dev.baseline_vals[i]);
                }
                g_dev.want_override[i] = false;
            }
            g_dev.cheats_applied = false;
            std::printf("[acvd-devtools] cmd: cleared all g_DebugSetting flags\n");
            break;
        case acv::DevCommandKind::Pause:
            if (acv::devtools_gameplay_cheats_allowed(online_locked)) {
                g_dev.paused = (cmd.u32_arg != 0u);
                if (!g_dev.paused) g_dev.step_budget = 0u;
                std::printf("[acvd-devtools] cmd: pause = %d\n", g_dev.paused ? 1 : 0);
            }
            break;
        case acv::DevCommandKind::Step:
            if (acv::devtools_gameplay_cheats_allowed(online_locked)) {
                g_dev.paused = true;
                g_dev.step_budget += cmd.u32_arg;
                std::printf("[acvd-devtools] cmd: step +%u frames\n", cmd.u32_arg);
            }
            break;
        case acv::DevCommandKind::SetFps60:
            if (acv::devtools_gameplay_cheats_allowed(online_locked)) {
                acv::fps_set_60fps(cmd.u32_arg != 0u);
                std::printf("[acvd-devtools] cmd: fps60 = %u\n", cmd.u32_arg);
            }
            break;
        case acv::DevCommandKind::DumpTelemetry:
            g_dev.force_dump_next = true;
            break;
        case acv::DevCommandKind::Invalid:
            break;
        }
    }
    std::fflush(stdout);
}

void read_active_scene_vtables(uint32_t& root_vt, uint32_t& child_vt, uint32_t& sub_vt)
{
    root_vt = child_vt = sub_vt = 0u;
    if (!vm_base) return;
    /* BLUS31194 v01.02 scene hierarchy:
     *   AppMenuSystem (0x01F72A5C) -> +0x3C SceneMgr -> +0x14 RootNode -> +0x0 RootScene
     *   RootScene -> +0x4C ChildScene, +0x50 SubMenu */
    const uint32_t app_ptr = vm_read32(kAddrAppInstance);
    if (!valid_ptr(app_ptr)) return;
    const uint32_t sm_ptr = vm_read32(app_ptr + 0x3Cu);
    if (!valid_ptr(sm_ptr)) return;
    const uint32_t root_node = vm_read32(sm_ptr + 0x14u);
    if (!valid_ptr(root_node)) return;
    const uint32_t root_ptr = vm_read32(root_node + 0x00u);
    if (!valid_ptr(root_ptr)) return;
    root_vt = vm_read32(root_ptr);
    const uint32_t child_ptr = vm_read32(root_ptr + 0x4Cu);
    if (valid_ptr(child_ptr)) child_vt = vm_read32(child_ptr);
    const uint32_t sub_ptr = vm_read32(root_ptr + 0x50u);
    if (valid_ptr(sub_ptr)) sub_vt = vm_read32(sub_ptr);
}

} // namespace

void devtools_install_hooks()
{
    if (env_truthy("ACV_MENU_DEBUG")) {
        g_dev.menu_debug_enabled.store(true, std::memory_order_release);
        std::printf("[acvd-devtools] ACV_MENU_DEBUG=1 armed (OPD 0x%08X patched in prework; offline only)\n",
                    kAddrScrIsMenuDebugOpd);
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
    apply_menu_debug_opd_patch(online_locked);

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
            std::printf("[acvd-devtools] queued %zu g_DebugSetting flag(s) (applied offline after boot)\n",
                        parsed.size());
        }
        for (const auto& u : unknown) {
            std::fprintf(stderr, "[acvd-devtools] unknown/invalid ACV_DEBUG_FLAGS entry: '%s'\n", u.c_str());
        }
        std::fflush(stdout);
    }

    if (const char* cmd_env = std::getenv("ACV_DEV_CMD_FILE"); cmd_env && cmd_env[0]) {
        g_dev.cmd_file_path = cmd_env;
        std::printf("[acvd-devtools] live command file: %s\n", g_dev.cmd_file_path.c_str());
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
            std::printf("[acvd-devtools] JSONL telemetry log -> %s\n", tel_env);
        } else {
            std::fprintf(stderr, "[acvd-devtools] failed to open ACV_TELEMETRY_LOG='%s'\n", tel_env);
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
    acv::sortie_telemetry_init_from_env(acv::SortieTitleId::Acvd, online_locked,
                                        static_cast<uint32_t>(acv::fps_get_target_vblank_mhz()));
    if (acv::sortie_telemetry_env_active()) {
        g_dev.telemetry_active.store(true, std::memory_order_release);
    }
}

void devtools_on_flip(bool online_locked, bool fps60_active, float measured_fps, uint64_t flip_gen)
{
    if (!g_dev.prework_done.load(std::memory_order_acquire)) return;

    online_locked = online_locked || is_devtools_online_locked();
    const uint64_t now = dev_now_ms();
    bool should_sleep_pause = false;
    std::string emit_json;

    {
        std::lock_guard<std::mutex> lk(g_dev.mtx);
        poll_cmd_file_locked(now, online_locked);
        sync_debug_flags_locked(online_locked);

        if (g_dev.paused && acv::devtools_gameplay_cheats_allowed(online_locked)) {
            if (g_dev.step_budget > 0u) {
                --g_dev.step_budget;
            } else {
                should_sleep_pause = true;
            }
        }

        if (acv::sortie_telemetry_env_active()) {
            uint32_t rvt = 0u, cvt = 0u, svt = 0u;
            read_active_scene_vtables(rvt, cvt, svt);
            const float lpos[3] = { 0.0f, 0.0f, 0.0f };
            const float lvel[3] = { g_dev.live.vx, g_dev.live.vy, g_dev.live.vz };
            const float cpos[3] = { g_dev.live.cam_x, g_dev.live.cam_y, g_dev.live.cam_z };
            acv::sortie_telemetry_record_live_flip(
                flip_gen, now * 1000ull,
                g_dev.live.dt > 0.0f ? g_dev.live.dt : (measured_fps > 1.0f ? 1.0f / measured_fps : 1.0f / 60.0f),
                cvt ? cvt : rvt,
                g_dev.live.has_move_ctrl, g_dev.live.move_ctrl_va, lpos, lvel,
                g_dev.live.has_camera, cpos, g_dev.live.cam_fov_deg, g_dev.live.cam_aspect,
                g_dev.live.last_col_vclose, g_dev.live.kick_frames);
        }

        const bool want_log = (g_dev.telemetry_fp != nullptr) || g_dev.telemetry_stderr;
        if (want_log && (g_dev.force_dump_next || (now - g_dev.telemetry_last_ms) >= g_dev.telemetry_interval_ms)) {
            g_dev.telemetry_last_ms = now;
            g_dev.force_dump_next = false;

            acv::DevTelemetrySample s = g_dev.live;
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
            emit_json = acvd::devtools_format_telemetry_json(s);
            if (g_dev.telemetry_fp) {
                std::fprintf(g_dev.telemetry_fp, "%s\n", emit_json.c_str());
                std::fflush(g_dev.telemetry_fp);
            }
        }
    }

    if (!emit_json.empty() && g_dev.telemetry_stderr) {
        std::fprintf(stderr, "[acvd-telemetry] %s\n", emit_json.c_str());
    }

    while (should_sleep_pause) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const bool now_online = is_devtools_online_locked();
        std::lock_guard<std::mutex> lk(g_dev.mtx);
        poll_cmd_file_locked(dev_now_ms(), now_online);
        sync_debug_flags_locked(now_online);
        if (!g_dev.paused || !acv::devtools_gameplay_cheats_allowed(now_online)) {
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

#else /* ACVD_DEVTOOLS_UNIT_TEST || !PS3_GAME_SPLIT */

void devtools_install_hooks() {}
void devtools_prework() {}
void devtools_on_flip(bool, bool, float, uint64_t) {}
void devtools_record_move_ctrl(uint32_t, float, float, float, float, float, float, float, float, float) {}
void devtools_record_camera(float, float, float, float, float) {}

#endif

} // namespace acvd

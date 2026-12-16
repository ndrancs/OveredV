/* acv_devtools.h: Clean-room opt-in developer debug & testing tooling for OveredV
 * (Armored Core V BLUS30516 v01.03).
 *
 * Strictly opt-in via ACV_* environment variables; zero runtime impact for normal play.
 * All gameplay-altering debug flags and pause/step controls are HARD-LOCKED OFF
 * whenever online play (World Mode / OVERED / INDEPENDENT lobbies/sorties) is active. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace acv {

struct DebugSceneSpec {
    const char* name;   /* Exact retail AppSceneContext::CreateScene name */
    const char* alias;  /* Short CLI/env alias (case-insensitive) */
    uint32_t    vtable; /* Known BLUS30516 v01.03 scene vtable VA (0 if unknown/shared) */
    const char* desc;
};

struct DebugFlagSpec {
    const char* name;        /* Canonical snake_case flag name */
    uint32_t    offset;      /* Offset from g_DebugSetting (0x01D12BCC) */
    uint32_t    enable_val;  /* Default value written when enabled with no "=N" */
    uint32_t    disable_val; /* Default value written when disabled with "=0" */
    const char* desc;
};

struct DebugFlagAssignment {
    const DebugFlagSpec* spec = nullptr;
    uint32_t             value = 0u;
};

enum class DevCommandKind {
    Invalid = 0,
    SetFlag,
    ClearFlags,
    Pause,
    Step,
    SetFps60,
    DumpTelemetry,
};

struct DevCommand {
    DevCommandKind       kind = DevCommandKind::Invalid;
    const DebugFlagSpec* flag = nullptr;
    uint32_t             u32_arg = 0u;
    int32_t              i32_arg = 0;
};

struct DevTelemetrySample {
    uint64_t flip_gen = 0ull;
    uint64_t mono_ms = 0ull;
    float    fps = 0.0f;
    bool     fps60_active = false;
    bool     online_locked = false;
    bool     paused = false;

    uint32_t root_scene_vt = 0u;
    uint32_t child_scene_vt = 0u;
    uint32_t submenu_vt = 0u;

    /* Latest AcMoveCtrl / KickMove / BodyCol readings */
    bool     has_move_ctrl = false;
    uint32_t move_ctrl_va = 0u;
    float    dt = 0.0f;
    float    vx = 0.0f;
    float    vy = 0.0f;
    float    vz = 0.0f;
    float    ay = 0.0f;
    float    vcap = 0.0f;
    float    gscale = 0.0f;
    float    drag = 0.0f;
    float    extra_y = 0.0f;
    uint32_t kick_frames = 0u;
    float    kick_max_vy = 0.0f;
    float    last_col_vclose = 0.0f;

    /* Latest CamDesc readings */
    bool     has_camera = false;
    float    cam_x = 0.0f;
    float    cam_y = 0.0f;
    float    cam_z = 0.0f;
    float    cam_fov_deg = 0.0f;
    float    cam_aspect = 0.0f;

    /* Bitmask of active g_DebugSetting flags (indexed by devtools_flag_table()) */
    uint32_t active_flags_mask = 0u;
};

/* Pure-logic tables & parsers (unit-tested with zero PS3 runtime dependencies) */
const DebugSceneSpec* devtools_scene_table(size_t* out_count);
const DebugFlagSpec*  devtools_flag_table(size_t* out_count);

/* Resolve an exact scene name OR friendly alias (case-insensitive).
 * Returns canonical scene name (<= 30 ASCII chars) or nullptr if invalid/too long. */
const char* devtools_resolve_init_scene(const char* raw);

/* Resolve a guest scene object vtable VA to a human-readable scene name (or "Unknown"). */
const char* devtools_scene_name_for_vtable(uint32_t vtable_va);

/* Lookup a g_DebugSetting flag by canonical name (case-insensitive). */
const DebugFlagSpec* devtools_find_flag(const char* name);

/* Parse comma/semicolon-separated flag list such as "inf_en,pacifist,no_hud=1,slowdown_fps=15".
 * Unknown tokens are appended to out_unknown (if non-null) and skipped. */
std::vector<DebugFlagAssignment> devtools_parse_flag_list(
    const char* raw, std::vector<std::string>* out_unknown = nullptr);

/* Parse one line from ACV_DEV_CMD_FILE:
 *   "flag <name> [0|1|uint]"
 *   "clear_flags"
 *   "pause <0|1>"
 *   "step [N]"
 *   "fps60 <0|1>"
 *   "dump" */
DevCommand devtools_parse_command(const char* line);

/* Online anti-cheat gate: ALWAYS false when online play is active. */
bool devtools_gameplay_cheats_allowed(bool online_locked);

/* Format a telemetry sample as a compact single-line JSON object (no trailing newline). */
std::string devtools_format_telemetry_json(const DevTelemetrySample& s);

/* Runtime hooks (no-ops under ACV_DEVTOOLS_UNIT_TEST) */
void devtools_install_hooks();
void devtools_prework();
void devtools_on_flip(bool online_locked, bool fps60_active, float measured_fps, uint64_t flip_gen);
void devtools_record_move_ctrl(uint32_t ctrl_va, float dt, float vx, float vy, float vz,
                               float ay, float vcap, float gscale, float drag, float extra_y);
void devtools_record_kick(uint32_t ctrl_va, float dt, float vx, float vy, float vz,
                          float ay, float vcap, float gscale, float drag, float extra_y);
void devtools_record_body_col(float v_close_kmh);
void devtools_record_camera(float x, float y, float z, float fov_deg, float aspect);

} // namespace acv

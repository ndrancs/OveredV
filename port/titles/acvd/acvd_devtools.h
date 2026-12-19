/* acvd_devtools.h: Clean-room opt-in offline developer debug & testing tooling
 * for Armored Core: Verdict Day (BLUS31194 v01.02) in OveredV.
 *
 * Strictly opt-in via ACV_* environment variables; zero runtime impact for normal play.
 * Offline singleplayer only; gameplay-altering flags and pause/step controls remain
 * hard-gated behind devtools_gameplay_cheats_allowed(online_locked). */
#pragma once

#include "acv_devtools.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace acvd {

/* Pure-logic BLUS31194 v01.02 tables & parsers (unit-tested with zero PS3 runtime deps) */
const acv::DebugSceneSpec* devtools_scene_table(size_t* out_count);
const acv::DebugFlagSpec*  devtools_flag_table(size_t* out_count);
const char*                devtools_resolve_init_scene(const char* raw);
const char*                devtools_scene_name_for_vtable(uint32_t vtable_va);
const acv::DebugFlagSpec*  devtools_find_flag(const char* name);
std::vector<acv::DebugFlagAssignment> devtools_parse_flag_list(
    const char* raw, std::vector<std::string>* out_unknown = nullptr);
acv::DevCommand            devtools_parse_command(const char* line);
std::string                devtools_format_telemetry_json(const acv::DevTelemetrySample& s);

/* Runtime hooks (no-ops under ACVD_DEVTOOLS_UNIT_TEST) */
void devtools_install_hooks();
void devtools_prework();
void devtools_on_flip(bool online_locked, bool fps60_active, float measured_fps, uint64_t flip_gen);
void devtools_record_move_ctrl(uint32_t ctrl_va, float dt, float vx, float vy, float vz,
                               float ay, float vcap, float gscale, float drag, float extra_y);
void devtools_record_camera(float x, float y, float z, float fov_deg, float aspect);

} // namespace acvd

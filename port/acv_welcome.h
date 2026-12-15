#pragma once

#include <cstddef>
#include <cstdint>

#ifndef OVEREDV_VERSION_STR
#define OVEREDV_VERSION_STR "v0.3.9-beta"
#endif

namespace acv {

/* Welcome Screen ("Notice of Online Service Termination") FMG IDs in
 * BLUS30516 v01.03 patch.bnd:\lang\<lang>\text\menu\welcometips.fmg. */
inline constexpr uint32_t kWelcomeNoticeHeaderId = 8u;
inline constexpr uint32_t kWelcomeNoticeBodyId   = 1008u;

/* Keep kWelcomeNotesVersion and kWelcomeNoticeBodyText updated on every release
 * (enforced by test_acv_welcome and scripts/test_extract_release_notes.py; body <= 191 UTF-16 units). */
inline constexpr const char* kWelcomeNotesVersion     = "v0.3.9-beta";
inline constexpr const char* kWelcomeNoticeHeaderText = "OveredV - Welcome";
inline constexpr const char* kWelcomeNoticeBodyText =
    "OveredV " OVEREDV_VERSION_STR "\n"
    "Fixes: Mock Battle loadout/controls, Briefing AC Data\n"
    "hang, Start+Select overlay, FCS Box reticle & online\n"
    "toggles.\n"
    "https://github.com/shameless-vibecoder/OveredV";

/* Pure ordered gate. Disabling or any unexpected message fails closed.
 * The runtime owns one instance for the lifetime of the process. */
class BootNagGate {
public:
    enum class Action { PassThrough, SkipOk, SkipCancel };
    Action next(uint32_t msg_id, uint32_t btn_mode, bool enabled = true);
    void close() { stage_ = 3; }
private:
    unsigned stage_ = 0;
};

struct WelcomeSnapshot {
    bool active = false;
    uint64_t generation = 0;
    uint32_t current_page = 0;
    uint32_t page_count = 0;
    uint64_t last_seen_us = 0; // steady-clock microseconds
};

void welcome_set_skip_boot_nags(bool enabled);
WelcomeSnapshot welcome_get_snapshot();
bool welcome_is_active_now();

/* In-place patch of a big-endian UTF-16 FromSoftware FMG buffer.
 * Strictly bounds-checked against max_buf_bytes and the FMG's own file_size,
 * and refuses to overwrite if the replacement exceeds the original entry's
 * UTF-16 code-unit length (so no byte past the original NUL terminator is
 * ever touched). Returns true on success. */
bool patch_fmg_utf16be_inplace(uint8_t* fmg_buf, size_t max_buf_bytes,
                               uint32_t target_id, const char* replacement_utf8);

/* Patch both the Welcome Screen server-termination header (ID 8) and body
 * (ID 1008) inside a loaded welcometips.fmg buffer. Returns count patched
 * (0, 1, or 2). */
int patch_welcome_tips_fmg(uint8_t* fmg_buf, size_t max_buf_bytes);

#ifndef ACV_WELCOME_UNIT_TEST
/* Install boot task, WelcomeTips loader and owner Update hooks.
 * ACV_WELCOME_STOCK=1 disables only the FMG text replacement. */
void welcome_install_hooks();
#endif

}  // namespace acv

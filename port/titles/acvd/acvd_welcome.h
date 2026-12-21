#pragma once
/* Armored Core: Verdict Day (BLUS31194 v01.02) welcome-screen & offline boot-nag hooks. */

#include <cstddef>
#include <cstdint>
#include "acv_welcome.h"

namespace acvd {

inline constexpr uint32_t kWelcomeNoticeHeaderId = 8u;
inline constexpr uint32_t kWelcomeNoticeBodyId   = 1008u;

inline constexpr const char* kWelcomeNoticeHeaderText = "OveredV - ACVD Alpha";
inline constexpr const char* kWelcomeNoticeBodyText =
    "OveredV " OVEREDV_VERSION_STR " (ACVD Alpha)\n"
    "Armored Core: Verdict Day PC port.\n"
    "Free Battle, Co-op & RPCS3 Crossplay.\n"
    "https://overed.link";

/* Ordered offline boot-nag gate for BLUS31194 v01.02 ({30000, 30023, 30124}). */
class BootNagGate {
public:
    enum class Action { PassThrough, SkipOk, SkipCancel };
    Action next(uint32_t msg_id, uint32_t btn_mode, bool enabled = true);
    void close() { stage_ = 3; }
private:
    unsigned stage_ = 0;
};

int patch_welcome_tips_fmg(uint8_t* fmg_buf, size_t max_buf_bytes);
void welcome_set_skip_boot_nags(bool enabled);
acv::WelcomeSnapshot welcome_get_snapshot();
bool welcome_is_active_now();
void welcome_install_hooks();

} // namespace acvd

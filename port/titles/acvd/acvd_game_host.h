#pragma once
/* Registers the Armored Core: Verdict Day (BLUS31194 v01.02) split-host adapter
 * into overed::title_hooks_registry(). No-op in monolithic ACV-only builds. */

namespace acvd {

#ifdef PS3_GAME_SPLIT
void register_title_hooks();
#else
inline void register_title_hooks() {}
#endif

} // namespace acvd

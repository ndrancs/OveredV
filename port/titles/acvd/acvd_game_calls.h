/* acvd_game_calls.h: boundary table between the clean-room OveredV host executable
 * and the player-compiled freestanding ACVD game module (overedvd_game.so / .dll).
 *
 * Target binary: Armored Core: Verdict Day (BLUS31194 v01.02).
 *
 * Scoped under namespace acvd_game_calls so Armored Core V (BLUS30516 v01.03) and
 * Armored Core: Verdict Day (BLUS31194 v01.02) coexist cleanly in one host binary. */
#pragma once

/* All 145 CMenuDialog::Update (vt[+0x20]) virtuals in BLUS31194 v01.02 */
#define ACVD_CMENUDIALOG_UPDATES(X) \
    X(0021DAF0) X(0021EEA0) X(0021FEC8) X(00226118) X(0022CF10) X(00259D18) X(0025BAD8) X(0025D6B0) \
    X(00267798) X(00269330) X(00269B5C) X(004F6308) X(004F715C) X(004F77CC) X(004FA30C) X(004FC8F8) \
    X(004FD470) X(004FD4C4) X(005006A8) X(005015F8) X(00501844) X(005018F0) X(00502C20) X(00506C10) \
    X(00509F60) X(0050AB64) X(0050AD1C) X(0050D088) X(0050D258) X(0050F0A4) X(0050FA2C) X(00515418) \
    X(005189D0) X(00518C80) X(0051CB74) X(0051E79C) X(0051E7F0) X(0051E844) X(0051EFBC) X(00522EF8) \
    X(00522F4C) X(0052C7C0) X(0052F598) X(0052F5BC) X(0052F610) X(00531C1C) X(00537090) X(0053BAC8) \
    X(0053D2E8) X(0053DE1C) X(0053DE84) X(0053E550) X(00543F68) X(00543FFC) X(00551840) X(00555A40) \
    X(005567C4) X(005569E8) X(00559C80) X(0055AFE4) X(0055D100) X(0055F24C) X(005616A0) X(00561D28) \
    X(00563568) X(005635BC) X(00564E20) X(00565F80) X(0056D150) X(0057114C) X(00573F18) X(005743A0) \
    X(00574FD4) X(0057B3A4) X(0057D198) X(00583720) X(005860B4) X(00587518) X(00588A60) X(0058B414) \
    X(0058FF50) X(005933C8) X(005A0BA4) X(005A3C30) X(005A8540) X(005AC524) X(005AEC3C) X(005B1638) \
    X(005B9C50) X(005B9E28) X(005BD014) X(005BF948) X(005C8E9C) X(005CBAB0) X(005CC140) X(005D0F98) \
    X(005D370C) X(005D4AA0) X(005D6078) X(005D61A0) X(005D7578) X(005D845C) X(005DA9D0) X(005DD6B8) \
    X(005DF6A8) X(005E0AA0) X(005E3658) X(005ED398) X(005F0B08) X(005F4E78) X(005F50B4) X(005F7C68) \
    X(00606F00) X(006086B4) X(0060BE10) X(00611AB4) X(00628F08) X(006650B4) X(0066E1F0) X(0066F424) \
    X(00670830) X(006824A4) X(006825F4) X(006830A0) X(006974D8) X(00697970) X(00697AD8) X(006F1320) \
    X(006F2720) X(007065A0) X(0073FB10) X(00740A18) X(007AC814) X(00860768) X(008CD7F8) X(00915EA8) \
    X(00976530) X(0098A6B0) X(009DD8F8) X(009F4924) X(009F6F80) X(00CC555C) X(00F56860) X(00F56E88) \
    X(00FD5708)

/* All 45 CMenuDlgObj::Update (vt[+0x20]) virtuals in BLUS31194 v01.02 */
#define ACVD_CMENUDLGOBJ_UPDATES(X) \
    X(00229CEC) X(0025A05C) X(0025BF1C) X(0025D994) X(00267A34) X(004BF098) X(004C2FE0) X(004C3754) \
    X(004C428C) X(004C43A4) X(004C5480) X(004C5850) X(004C7858) X(004D20A0) X(004D2B38) X(004F22B0) \
    X(004FDA04) X(004FDA58) X(00501AEC) X(0050AFE0) X(005237E4) X(0052FD6C) X(00531CD8) X(0053E018) \
    X(00540468) X(0055D9A8) X(0056176C) X(00564440) X(00570B4C) X(005755A4) X(005A9D54) X(005B6E30) \
    X(005CBE20) X(005DF784) X(005E0EF0) X(005ED920) X(005EDD80) X(00610258) X(00611D78) X(00883CE0) \
    X(009051B8) X(0099CB60) X(009DDF4C) X(009F6138) X(00FDE1F4)

/* Verified BLUS31194 v01.02 direct lifted PPU functions hooked or called by port/titles/acvd/ */
#define ACVD_DIRECT_GAME_CALLS(X) \
    X(002E3790) /* DamageObj::SetTransform virtual (vt[+0x58], 60 FPS Kick reach parity) */ \
    X(002F4AD0) /* UnacCustomAi virtual caller #1 (calls 003FA8A0 on *(this+0x46C0)) */ \
    X(002F8BD4) /* UnacCustomAi virtual caller #2 (calls 003FA8A0 on r4) */ \
    X(002F9FC0) /* UnacCustomAi virtual caller #3 (calls 003FA8A0 on this) */ \
    X(002FA4E8) /* UnacCustomAi virtual caller #3 secondary-vtable thunk (-> 002F9FC0) */ \
    X(00303B60) /* UnacTargetEval container Update virtual (loops 003F71B0 over [*(this+0x14)..*(this+0x18))) */ \
    X(0030D5C0) /* AcAiCtrl::Update virtual #1 (calls 0031DAE8 on this and 0033465C on this+0x2058) */ \
    X(003163D4) /* AcAiCtrl::Update virtual #2 (calls 0031DAE8 on this) */ \
    X(0031DAE8) /* AcAiContext::Update (UNAC/AC AI +0x2C0 frame countdown) */ \
    X(0033465C) /* AiSubCtrl::Update (UNAC/AI +0x100 frame countdown) */ \
    X(003363F4) /* OwParamRateGetter (vtbl 0x01CCCD90 +0x0C) */ \
    X(003E9A68) /* AiTacticalEval::Update (UNAC/AI +0x30 10-frame cooldown) */ \
    X(003EA73C) /* AiTacticalEval::Update virtual thunk (-> 003EA740) */ \
    X(003EA740) /* AiTacticalEval::Update virtual caller (calls 003E9A68 on this) */ \
    X(003F71B0) /* UnacTargetEval::Tick (UNAC +0x34 and +0x38 frame countdowns) */ \
    X(003FA8A0) /* UnacCustomAi::AddEntry (UNAC chip +0x10 3-frame TTL) */ \
    X(004C3484) /* CMenuSliderCtrl::SetPos */ \
    X(004CBFC0) /* CMenuGridCtrl::GetCursorRect (vt[+0x54]) */ \
    X(004CC380) /* CMenuListCtrl::GetCursorRect (vt[+0x54]) */ \
    X(004CD398) /* CMenuListCtrl::SetCur */ \
    X(005196F8) /* ShortKeyGuide::SetObjText */ \
    X(00519808) /* ShortKeyGuide::GetTextObj */ \
    X(005198B8) /* ShortKeyGuide::GetIconObj */ \
    X(00519968) /* ShortKeyGuide::Draw (vt[+0x1C]) */ \
    X(0065CCB0) /* Garage scene GetClearColor virtual (inside func_00A31C50) */ \
    X(00681440) /* MissionFrontend Co-op Friend AC Emblem/Arrow Update (vtbl 0x01C9A76C +0x08) */ \
    X(006A2408) /* VsFE_Player Versus Friend AC Emblem/Arrow Update (vtbl 0x01C9B0EC +0x08) */ \
    X(007B5EFC) /* WelcomeTips::Init (BLUS31194 v01.02) */ \
    X(007B7AF0) /* WelcomeOwner::Update (BLUS31194 v01.02) */ \
    X(008BF5B8) /* DecalPasteScene::Update (vtbl 0x01CB7F98 +0x20) */ \
    X(008D4918) /* EmblemEditScene::Update (vtbl 0x01CB9240 +0x20) */ \
    X(00928D9C) /* BootMsgTask::Start (BLUS31194 v01.02) */ \
    X(00A06B40) /* Combat scene GetClearColor virtual (inside func_00A31C50) */ \
    X(00A13424) /* IngameWorldImpl frustum sync virtual (world_obj + 0x1150) */ \
    X(00A17E10) /* Ingame HUD render pass pure virtual */ \
    X(00A18408) /* CamCtrl::Update (brackets 0.20f camera lerp) */ \
    X(00A321F0) /* Deferred render-thread scene camera/viewport setup virtual (vtbl 0x01CC8298 +0x08) */ \
    X(00A37D78) /* Occlusion depth-pass frustum builder/restorer virtual (vtbl 0x01CC84E8) */ \
    X(00A38350) /* Occlusion query buffer update virtual entrypoint */ \
    X(00A39510) /* Occlusion query buffer update #2 virtual entrypoint */ \
    X(00A3A580) /* Combat CSM shadow cascade splitter virtual */ \
    X(00F76C18) /* DrawThread render queue executor (Performance Mode compaction) */ \
    X(00A47A58) /* Combat scene frustum & occlusion cull virtual entrypoint */ \
    X(00A5B7C0) /* Combat scene render/occlusion dispatch virtual entrypoint */ \
    X(00A81500) /* WorldVisibilityTester::FrustumCullBvh (BVH frustum culler) */ \
    X(00A81EC0) /* WorldVisibilityTester::Update virtual (vtbl 0x01CC9460 +0x08) */ \
    X(00A8EFE0) /* AcMoveCtrl::vt[+0x80] approach stick (60 FPS O(1/dt) denominator fix) */ \
    X(00A9227C) /* AcMoveCtrl::PostUpdate (explicit-Euler vertical drag) */ \
    X(00A93020) /* AcMoveCtrl::KickMove virtual (60 FPS Kick reach tracker + trace) */ \
    X(00A943C0) /* SubMoveCtrl direct wrapper #4 (+0xC0 countdown) */ \
    X(00A946F0) /* SubMoveCtrl direct wrapper #3 (+0xC0 countdown) */ \
    X(00A9C0FC) /* SubMoveCtrl::Update (+0xC0 frame countdown) */ \
    X(00AC06E0) /* KickAction::Update virtual (vt 0x01CCAB48 +0x10) */ \
    X(00AF68D0) /* AcBodyColListener::OnCollision (60 FPS tangential contact braking fix) */ \
    X(00B61FB0) /* AcBehaviorTimerSet (+0xDA8 = 3 frame timer) */ \
    X(00B97610) /* EnemyBladeUpdate1 (+0x540 frame countdown) */ \
    X(00B979C8) /* EnemyBladeWrap0 (+0x540 frame countdown) */ \
    X(00B9F0D8) /* BladeBehavior swept-capsule HitShape #1 Update virtual (calls 00B9E8D0) */ \
    X(00B9F920) /* BladeBehavior swept-capsule HitShape #2 Update virtual (calls 00B9F118) */ \
    X(00BA1888) /* EnemyBehavUpdate (+0x4F0 frame countdown) */ \
    X(00BECC20) /* EnemyWeaponTrig (+0x10 frame countdown) */ \
    X(00C6F4F8) /* EnemyBladeUpdate2 (+0xC frame countdown) */ \
    X(00C948C8) /* DamageObj::Update (+0x2AA int8 delay countdown) */ \
    X(00C983A8) /* DamageObjBase::SetTransform virtual (vt[+0x58] on 5/8 DamageObj subclasses) */ \
    X(00CF8868) /* CLockSightManager::Update */ \
    X(00D1D37C) /* WorldRayCastPairManager::FlipAndDispatchBatch (nop entry, Issue #70 drain guard) */ \
    X(00D1D380) /* WorldRayCastPairManager::FlipAndDispatchBatch (+4 body entry, Issue #70 drain guard) */ \
    X(00D1FF80) /* WorldRayCastPair::OnRayCastFinished virtual (Issue #70 Cleared-pair DL_PANIC guard) */ \
    X(00D20584) /* WorldRayCastPairTask::Execute virtual (Issue #70 pre-Clear RAYCAST drain guard) */ \
    X(00E94318) /* Battlefield selector getter (unassigned -1 -> Area 1 guard) */ \
    X(00EA9014) /* NetVsSceneAdminImpl::Update secondary-vtable thunk (-> 00EA9018) */ \
    X(00EA9018) /* NetVsSceneAdminImpl::Update virtual (120 FPS P2P 58 Hz pacer & ring guard) */ \
    X(00F0BB18) /* SubMoveCtrl direct wrapper #1 (+0xC0 countdown) */ \
    X(00F0BD1C) /* SubMoveCtrl direct wrapper #2 (+0xC0 countdown) */ \
    X(00F91088) /* DLFrustum::BuildPerspective */ \
    X(00FDEFF4) /* CMenuText::GetText (TOC 0x01DDCDF0) */ \
    X(01141F18) /* CamDesc::GetViewMatrix */ \
    X(011487C8) /* CamFollowUpdate1 (0.20f / 0.90f lerp) */ \
    X(011489A0) /* CamFollowUpdate2 (0.20f / 0.90f lerp) */ \
    X(01148BE4) /* CamFollowUpdate3 (0.20f / 0.90f lerp) */ \
    X(011BB57C) /* CMfcObject DLRuntimeClass singleton deleting dtor (vt_CMfcObject+0x1C OOB guard) */ \
    X(011BB5C0) /* CMfcObject DLRuntimeClass singleton complete dtor (vt_CMfcObject+0x18 OOB guard) */ \
    X(011E4214) /* Auxiliary occlusion frustum restorer virtual (vtbl 0x01CF72B4 -> 01183C38) */ \
    X(011E4830) /* Auxiliary occlusion depth-pass frustum builder virtual (vtbl 0x01CF72B0 -> 01183ECC) */ \
    X(011E4F20) /* Auxiliary occlusion frustum rebuild virtual entrypoint */ \
    X(012C55D4) /* CMenuManager::Update per-frame subobject virtual */ \
    X(014938A0) /* DLDefaultFlipController_Ps3Gcm::Flip */ \
    X(01493B68) /* DLDefaultFlipController_Ps3Gcm::SetFlipMode */ \
    X(014940A0) /* DLFrameSkipFlipController_Ps3Gcm::Flip */ \
    X(0149493C) /* DLFrameSkipFlipController_Ps3Gcm::SetFlipMode */ \
    X(01846CF8) /* Frpg2RpcReply::OnResponse (Verdict War ACV_WORLD_TRACE=1 RPC response logger) */ \
    X(019B7EA8) /* Frpg2ServerClient::Initialize (Verdict War Gate host/port/PEM override) */ \
    X(019C2B40) /* Frpg2Login::Tick (Verdict War login state trace) */ \
    X(01A6B7D4) /* UnacCustomAi virtual caller #1 TOC thunk (-> 002F4AD0) */ \
    X(01A6FFB4) /* UnacTargetEval container Update TOC thunk (-> 00303B60) */

#define ACVD_ALL_GAME_CALLS(X) \
    ACVD_DIRECT_GAME_CALLS(X) \
    ACVD_CMENUDIALOG_UPDATES(X) \
    ACVD_CMENUDLGOBJ_UPDATES(X)

#if defined(__cplusplus) && defined(PS3_GAME_SPLIT) && !defined(PS3_GAME_MODULE)
struct ppu_context;
namespace acvd_game_calls {
#define ACVD_GAME_CALL_DECL_(HEX) void f_##HEX(ppu_context* ctx);
ACVD_ALL_GAME_CALLS(ACVD_GAME_CALL_DECL_)
#undef ACVD_GAME_CALL_DECL_
} // namespace acvd_game_calls
#define ACVD_LIFTED_FN(HEX) acvd_game_calls::f_##HEX
#endif

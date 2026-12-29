/* acv_game_calls.h: boundary table between the clean-room OveredV host executable
 * and the player-compiled freestanding game module (overedv_game.so / overedv_game.dll).
 *
 * In monolithic builds (OVEREDV_SPLIT=OFF): ACV_LIFTED_FN(HEX) resolves directly
 * to func_<HEX> in the lifted PPU translation units.
 *
 * In split builds (PS3_GAME_SPLIT): each lifted function becomes a host-side
 * forwarder in acv_game_calls::f_<HEX> whose target pointer is resolved from
 * the game module's function_table at load time (acv_game_host.cpp). */
#pragma once

/* All 112 CMenuDialog::Update (vt[+0x20]) virtuals in BLUS30516 v01.03 */
#define ACV_CMENUDIALOG_UPDATES(X) \
    X(004876A0) X(004B86D8) X(004B8724) X(004C8188) X(004C8CD8) X(004C92F4) X(004CAD0C) X(004CAD80) \
    X(004CADF4) X(004D0004) X(004D1698) X(004D2FE4) X(004D6618) X(004DC144) X(004E3310) X(004E46C8) \
    X(004E7320) X(004E7374) X(004E73C8) X(004E7A4C) X(004E7BA8) X(004E8B9C) X(004E9430) X(004EE3E8) \
    X(004F1F88) X(004F2BF8) X(004F2EB4) X(004F4D28) X(004F6F78) X(004F8970) X(004F92F0) X(004FC948) \
    X(004FF384) X(004FFFF0) X(00503C94) X(00516CEC) X(00516D40) X(0051747C) X(0051AE58) X(0051AEAC) \
    X(00522D58) X(00526A34) X(0052A76C) X(0052BD48) X(0052C490) X(0052E584) X(0052F668) X(0052F7BC) \
    X(00532470) X(005335C4) X(0053C748) X(00543388) X(00543CAC) X(00543E98) X(00546EE0) X(00547FA8) \
    X(00549D2C) X(0054A494) X(0054C03C) X(00550680) X(00551C34) X(00552630) X(00554828) X(00554BD8) \
    X(0055AB98) X(0055E298) X(0055E5E0) X(0055F494) X(005650A0) X(0056BCEC) X(0056D708) X(0056F9E8) \
    X(00575674) X(0057C9B4) X(0057E9E0) X(00581CFC) X(00582B50) X(0058463C) X(005877CC) X(0058B1A8) \
    X(0058EA64) X(00592D6C) X(0059B548) X(0059B738) X(0059FD60) X(005A354C) X(005A5190) X(005A7728) \
    X(005A863C) X(005AAAA0) X(005AE280) X(005AFDB8) X(005B25A0) X(005EFF38) X(005F8B48) X(005F9D98) \
    X(005FB0D0) X(0060E5E0) X(0060E9A8) X(0060F1E8) X(00625FAC) X(006265B8) X(00651200) X(007063F4) \
    X(007169A0) X(00780174) X(00780F24) X(007FC1F0) X(0081A324) X(0092EA68) X(009745CC) X(00CBE8B0)

/* All 32 CMenuDlgObj::Update (vt[+0x20]) virtuals in BLUS30516 v01.03 */
#define ACV_CMENUDLGOBJ_UPDATES(X) \
    X(00495000) X(004985AC) X(0049897C) X(00499824) X(0049C9F0) X(004A48A0) X(004A4E90) X(004C90F0) \
    X(004E4960) X(004E7D40) X(004E7F20) X(004F4FF8) X(0051B5F0) X(0051B6DC) X(005265A8) X(0052BF0C) \
    X(0052F0BC) X(0054A6F8) X(0054C33C) X(005503E4) X(00551D0C) X(00553FCC) X(0055FA98) X(00598640) \
    X(0059B9A4) X(005AE388) X(005B02A0) X(00659424) X(00715414) X(0071FA84) X(008EF8D0) X(009659FC)

/* Direct lifted PPU functions hooked or called by port/ */
#define ACV_DIRECT_GAME_CALLS(X) \
    X(00199738) /* DrawThread render-queue DRAWPHASE state binder */ \
    X(001A09A0) /* DrawThread render-queue post-pass finalize */ \
    X(001C75E0) /* Save DLC/voice validation virtual (preserves controls/options on missing DLC voice) */ \
    X(001CA8F8) /* DrawThread render queue executor (per-DRAWPHASE compaction) */ \
    X(001FDD08) /* OveredWeapon param vt[+0xC] charge-rate getter (60 FPS OW charge parity) */ \
    X(00212EE0) /* DLFrustum::BuildPerspective (projection + 6 frustum planes + VP) */ \
    X(002349AC) /* DrawThread pre-execute TLS/context acquire */ \
    X(00235948) /* DrawThread post-execute TLS/context release */ \
    X(00237370) /* DrawThread conditional post-execute sync */ \
    X(00299108) /* DamageObj::SetTransform virtual (vt[+0x58], 60 FPS Kick reach parity) */ \
    X(00442598) /* DesDoc::Reset (clears stale DesDoc+0x08 before Versus Briefing AC Data) */ \
    X(00442C6C) /* PartKey::GetCategory (maps slot category to param category 0..13) */ \
    X(0044D220) /* PartsDB::Instance (regulation.bnd acvparts.bin table directory) */ \
    X(0046B6A8) /* DecalPartSelect helper Update */ \
    X(004987A0) /* CMenuSliderCtrl::SetPos */ \
    X(0049F978) /* CMenuGridCtrl::GetCursorRect */ \
    X(0049FC78) /* CMenuListCtrl::GetCursorRect */ \
    X(004A0CD0) /* CMenuListCtrl::SetCur */ \
    X(004F0924) /* EmblemPieceSelect / EmblemSelect ScrollBar updater */ \
    X(00500AF4) /* ShortKeyGuide::GetTextObj(mgr, slot_idx) */ \
    X(00500BB0) /* ShortKeyGuide::GetIconObj(mgr, slot_idx) */ \
    X(00500C70) /* ShortKeyGuide::Draw virtual (vtbl 0x01B1BB88 +0x1C) */ \
    X(00500FCC) /* ShortKeyGuide::SetObjText(mgr, obj, utf16_be) */ \
    X(005E4B6C) /* Garage scene GetClearColor virtual (inside func_00A273E0) */ \
    X(0060D238) /* MissionFrontend Co-op Friend AC Emblem/Arrow Update (vtbl 0x01B22880 +0x08) */ \
    X(0062F928) /* VsFE_Player Versus Friend AC Emblem/Arrow Update (vtbl 0x01B23168 +0x08) */ \
    X(0065A0B4) /* CMenuText::GetText(obj, out_utf16_be, max_chars) */ \
    X(006DFDAC) /* Boot/Title GameFlow init (resets S+0x98) */ \
    X(006F1538) /* Base scene/dialog Update (called by func_0092CE50) */ \
    X(00825E48) /* WelcomeTips::Init */ \
    X(00827E50) /* WelcomeTips owner Update */ \
    X(0082A2E4) /* WorldSortieScene::OnEnter virtual (re-arms World Mode S+0x98 before Mock Battle/Briefing) */ \
    X(0087B3A8) /* VersusBriefingScene::OnAction virtual (resets stale DesDoc on r4==1 AC Data) */ \
    X(0088E368) /* LobbySceneManager::Enter (online jobs & lobby gate) */ \
    X(00920888) /* DecalPasteScene::Update virtual (DecalPasteFront / DecalApply KB+M canvas) */ \
    X(0092CBF4) /* DecalPartSelect::SelectPart (tail-called by func_0092CE50) */ \
    X(0092EEB0) /* DecalSetScene::Update virtual (vtbl 0x01B44E00 +0x20, OK/Cancel mouse focus) */ \
    X(0092F940) /* DecalSetScene::SetState(scene_va, state: 0=slots, 1=picker, 2=OK/Cancel) */ \
    X(00936DB8) /* EmblemEditScene::Update virtual (EmblemPieceEdit1 KB+M canvas) */ \
    X(00986250) /* Boot message task Start */ \
    X(009890A8) /* SetupJob builder (World Mode S+0x98 gate) */ \
    X(009FCAD4) /* Combat scene GetClearColor virtual (inside func_00A273E0) */ \
    X(00A06ED8) /* IngameWorldImpl frustum sync virtual (vtbl 0x01B4D8D0 +0x18) */ \
    X(00A0B950) /* Ingame HUD render pass pure virtual (ACV_SniperMode detection) */ \
    X(00A0BF80) /* Combat camera controller Update virtual (60 FPS 0x01BE71FC lerp bracket -> 00DCA860) */ \
    X(00A2E238) /* Occlusion query buffer update virtual entrypoint */ \
    X(00A30070) /* Combat CSM shadow cascade splitter virtual (vtbl 0x01B4E8D0 +0x00) */ \
    X(00A3CC1C) /* Combat scene frustum & occlusion cull virtual entrypoint */ \
    X(00A51A30) /* Combat scene render/occlusion dispatch virtual entrypoint */ \
    X(00A88120) /* AcMoveCtrl::vt[+0x80] approach stick (60 FPS O(1/dt) denominator fix) */ \
    X(00A8B6F0) /* AcMoveCtrl::PostUpdate virtual (60 FPS kick vertical Euler drag fix) */ \
    X(00A8C4D8) /* AcMoveCtrl::KickMove virtual (ACV_FPS_TRACE kick telemetry) */ \
    X(00A92F9C) /* Enemy/Sub-MoveCtrl Update virtual (60 FPS +0x170 countdown pacer) */ \
    X(00AC5E80) /* KickAction::Update virtual (60 FPS TAE ID 15 phase & exit parity) */ \
    X(00B01680) /* BodyCol::Entry virtual (ACV_FPS_TRACE kick impact telemetry) */ \
    X(00B4E098) /* AC Action/TAE helper virtual (60 FPS [r11+0x8] countdown pacer) */ \
    X(00B7C194) /* AcBehavior +0xDC4 3-frame timer setter virtual (60 FPS 3->6 window) */ \
    X(00BAD7D8) /* Enemy/Blade behavior Update virtual (60 FPS +0x4EC countdown pacer) */ \
    X(00BADBE8) /* Enemy/Blade behavior Update wrapper virtual (direct-calls 00BAD7D8, +0x4EC) */ \
    X(00BB6120) /* BladeBehavior swept-capsule HitShape #1 Update virtual (vt 0x01B5AC40 +0x08) */ \
    X(00BB6968) /* BladeBehavior swept-capsule HitShape #2 Update virtual (vt 0x01B5ACA8 +0x08) */ \
    X(00BB943C) /* Enemy behavior Update virtual (60 FPS +0x49C countdown pacer) */ \
    X(00BE3134) /* Enemy/Weapon 2-frame trigger Update virtual (60 FPS +0x10 countdown pacer) */ \
    X(00C5CF18) /* Enemy/Blade behavior Update virtual (60 FPS +0xC countdown pacer) */ \
    X(00C895E0) /* DamageObj::Update virtual (60 FPS 2-frame hitshape activation delay fix) */ \
    X(00C8CB08) /* DamageObjBase::SetTransform virtual (vt[+0x58] on 5/8 DamageObj subclasses) */ \
    X(00CD8B38) /* ExplodeParamLookup::Get (regulation.bnd ExplodeParam table 0x34 lookup) */ \
    X(00CD9AA8) /* BulletParamLookup::Get (regulation.bnd Bullet*.bin table lookup) */ \
    X(00CF16D0) /* CLockSightManager::Update */ \
    X(00D17F64) /* WorldRayCastPairManager::FlipAndDispatchBatch (nop entry, Issue #70 drain guard) */ \
    X(00D17F68) /* WorldRayCastPairManager::FlipAndDispatchBatch (+4 body entry, Issue #70 drain guard) */ \
    X(00D1A8A8) /* WorldRayCastPair::OnRayCastFinished virtual (Issue #70 Cleared-pair DL_PANIC guard) */ \
    X(00D1AF14) /* WorldRayCastPairTask::Execute virtual (Issue #70 pre-Clear RAYCAST drain guard) */ \
    X(00DC3BF8) /* CamDesc::GetViewMatrix (camera aspect & FOV hook) */ \
    X(00DC9EC8) /* Camera follow Update virtual (60 FPS 0x01BE71FC 0.2f lerp bracket) */ \
    X(00DCA0AC) /* Camera follow Update virtual (60 FPS 0x01BE71FC 0.2f lerp bracket) */ \
    X(00DCA2FC) /* Camera follow Update virtual (60 FPS 0x01BE71FC 0.2f lerp bracket) */ \
    X(00FA5B0C) /* NetVsSceneAdminImpl::Update secondary-vtable thunk (120 FPS P2P 58 Hz pacer) */ \
    X(00FA5B10) /* NetVsSceneAdminImpl::Update virtual (120 FPS P2P 58 Hz pacer & ring guard) */ \
    X(00FCF1E8) /* AcvServerInterface::Initialize */ \
    X(01000440) /* PartHolder::SetServerPartsParam virtual (heals empty/poisoned weapon params) */ \
    X(0102BA48) /* Enemy/Blade behavior Update wrapper virtual (direct-calls 00BADBE8 -> 00BAD7D8, +0x4EC) */ \
    X(0102BAC4) /* Enemy/Blade behavior Update wrapper virtual (direct-calls 00BADBE8 -> 00BAD7D8, +0x4EC) */ \
    X(0102BD74) /* Enemy/Blade behavior Update wrapper virtual (direct-calls 00BAD7D8, +0x4EC) */ \
    X(0102BDF0) /* Enemy/Blade behavior Update wrapper virtual (direct-calls 00BAD7D8, +0x4EC) */ \
    X(0102FD9C) /* Sub-MoveCtrl Update wrapper virtual (direct-calls 00A92F9C, +0x170) */ \
    X(0102FFC8) /* Sub-MoveCtrl Update wrapper virtual (direct-calls 00A92F9C, +0x170) */ \
    X(010A3048) /* CMfcObject DLRuntimeClass singleton deleting dtor (vt_CMfcObject+0x1C OOB guard) */ \
    X(010A3098) /* CMfcObject DLRuntimeClass singleton complete dtor (vt_CMfcObject+0x18 OOB guard) */ \
    X(010A3910) /* DrawThread pre-execute render state query */ \
    X(010D3640) /* Auxiliary occlusion frustum rebuild virtual entrypoint */ \
    X(0117ABE0) /* DLDefaultFlipController_Ps3Gcm::Flip */ \
    X(0117AE68) /* DLDefaultFlipController_Ps3Gcm::SetFlipMode */ \
    X(011ABD60) /* DLFrameSkipFlipController_Ps3Gcm::Flip */ \
    X(011AC518) /* DLFrameSkipFlipController_Ps3Gcm::SetFlipMode */ \
    X(011C6BC4) /* CMenuManager::Update per-frame virtual */ \
    X(016F3730) /* AcvServerClient::GetItemData virtual (backfills omitted F6/F7 weapon params) */ \
    X(016F4F2C) /* AcvServerClient::Initialize (ACVSV config override) */ \
    X(016F6FC8) /* AcvServerClient::GetSingleItemData virtual (backfills omitted F6/F7 weapon params) */ \
    X(016F7020) /* AcvServerClient::GetJunkShopItemData virtual (backfills omitted F6/F7 weapon params) */ \
    X(016F704C) /* AcvServerClient::GetPartsShopItemData virtual (backfills omitted F6/F7 weapon params) */ \
    X(016F7078) /* AcvServerClient::GetShopSingleItemData virtual (backfills omitted F6/F7 weapon params) */ \
    X(018B3730) /* AcvServerLogin::Tick */

#define ACV_ALL_GAME_CALLS(X) \
    ACV_DIRECT_GAME_CALLS(X) \
    ACV_CMENUDIALOG_UPDATES(X) \
    ACV_CMENUDLGOBJ_UPDATES(X)

/* Extra runtime/host functions that overedv_game.so/.dll resolves by name via
 * ps3_host_api::title_fn (keeping ps3recomp's PS3_GAME_ABI=4 completely unchanged). */
#define ACV_GAME_TITLE_FUNCS(X) \
    X(spu_overlay_register_region_at) \
    X(spu_overlay_register_sig_region_at) \
    X(spu_coh_is_reserved) \
    X(spu_wrch_word) \
    X(spu_wrch_xfer_wait) \
    X(spu_llar_noop_commit) \
    X(spu_interp_run_until) \
    X(spu_indirect_branch_mt) \
    X(spu_call_invoke) \
    X(spu_depth_sample) \
    X(acv_host_yield) \
    X(acv_host_mono_ms) \
    X(acv_host_malloc) \
    X(acv_jqn_submit) \
    X(acv_jqn_outstanding) \
    X(acv_jqn_rsx_parked) X(acv_jqn_alloc_gate) X(acv_jqn_alloc_done) X(acv_jqn_wait_space) X(acv_jqn_wait_drained) \
    X(acv_jqn_ext_push) X(acv_jqn_ext_job_end)

#if defined(__cplusplus) && !defined(PS3_GAME_MODULE)
#ifndef PS3_GAME_SPLIT
#define ACV_LIFTED_FN(HEX) func_##HEX
#define ACV_GAME_CALL_DECL_(HEX) void func_##HEX(ppu_context* ctx);
ACV_ALL_GAME_CALLS(ACV_GAME_CALL_DECL_)
#undef ACV_GAME_CALL_DECL_
#else
namespace acv_game_calls {
#define ACV_GAME_CALL_DECL_(HEX) void f_##HEX(ppu_context* ctx);
ACV_ALL_GAME_CALLS(ACV_GAME_CALL_DECL_)
#undef ACV_GAME_CALL_DECL_
}
#define ACV_LIFTED_FN(HEX) acv_game_calls::f_##HEX
#define func_00199738 acv_game_calls::f_00199738
#define func_001A09A0 acv_game_calls::f_001A09A0
#define func_001C75E0 acv_game_calls::f_001C75E0
#define func_001CA8F8 acv_game_calls::f_001CA8F8
#define func_001FDD08 acv_game_calls::f_001FDD08
#define func_00212EE0 acv_game_calls::f_00212EE0
#define func_002349AC acv_game_calls::f_002349AC
#define func_00235948 acv_game_calls::f_00235948
#define func_00237370 acv_game_calls::f_00237370
#define func_00299108 acv_game_calls::f_00299108
#define func_00442598 acv_game_calls::f_00442598
#define func_00442C6C acv_game_calls::f_00442C6C
#define func_0044D220 acv_game_calls::f_0044D220
#define func_0046B6A8 acv_game_calls::f_0046B6A8
#define func_004987A0 acv_game_calls::f_004987A0
#define func_0049F978 acv_game_calls::f_0049F978
#define func_0049FC78 acv_game_calls::f_0049FC78
#define func_004A0CD0 acv_game_calls::f_004A0CD0
#define func_004F0924 acv_game_calls::f_004F0924
#define func_00500AF4 acv_game_calls::f_00500AF4
#define func_00500BB0 acv_game_calls::f_00500BB0
#define func_00500C70 acv_game_calls::f_00500C70
#define func_00500FCC acv_game_calls::f_00500FCC
#define func_005E4B6C acv_game_calls::f_005E4B6C
#define func_0060D238 acv_game_calls::f_0060D238
#define func_0062F928 acv_game_calls::f_0062F928
#define func_0065A0B4 acv_game_calls::f_0065A0B4
#define func_006DFDAC acv_game_calls::f_006DFDAC
#define func_006F1538 acv_game_calls::f_006F1538
#define func_00825E48 acv_game_calls::f_00825E48
#define func_00827E50 acv_game_calls::f_00827E50
#define func_0082A2E4 acv_game_calls::f_0082A2E4
#define func_0087B3A8 acv_game_calls::f_0087B3A8
#define func_0088E368 acv_game_calls::f_0088E368
#define func_00920888 acv_game_calls::f_00920888
#define func_0092CBF4 acv_game_calls::f_0092CBF4
#define func_0092EEB0 acv_game_calls::f_0092EEB0
#define func_0092F940 acv_game_calls::f_0092F940
#define func_00936DB8 acv_game_calls::f_00936DB8
#define func_00986250 acv_game_calls::f_00986250
#define func_009890A8 acv_game_calls::f_009890A8
#define func_009FCAD4 acv_game_calls::f_009FCAD4
#define func_00A06ED8 acv_game_calls::f_00A06ED8
#define func_00A0B950 acv_game_calls::f_00A0B950
#define func_00A0BF80 acv_game_calls::f_00A0BF80
#define func_00A2E238 acv_game_calls::f_00A2E238
#define func_00A30070 acv_game_calls::f_00A30070
#define func_00A3CC1C acv_game_calls::f_00A3CC1C
#define func_00A51A30 acv_game_calls::f_00A51A30
#define func_00A88120 acv_game_calls::f_00A88120
#define func_00A8B6F0 acv_game_calls::f_00A8B6F0
#define func_00A8C4D8 acv_game_calls::f_00A8C4D8
#define func_00A92F9C acv_game_calls::f_00A92F9C
#define func_00AC5E80 acv_game_calls::f_00AC5E80
#define func_00B01680 acv_game_calls::f_00B01680
#define func_00B4E098 acv_game_calls::f_00B4E098
#define func_00B7C194 acv_game_calls::f_00B7C194
#define func_00BAD7D8 acv_game_calls::f_00BAD7D8
#define func_00BADBE8 acv_game_calls::f_00BADBE8
#define func_00BB6120 acv_game_calls::f_00BB6120
#define func_00BB6968 acv_game_calls::f_00BB6968
#define func_00BB943C acv_game_calls::f_00BB943C
#define func_00BE3134 acv_game_calls::f_00BE3134
#define func_00C5CF18 acv_game_calls::f_00C5CF18
#define func_00C895E0 acv_game_calls::f_00C895E0
#define func_00C8CB08 acv_game_calls::f_00C8CB08
#define func_00CD8B38 acv_game_calls::f_00CD8B38
#define func_00CD9AA8 acv_game_calls::f_00CD9AA8
#define func_00CF16D0 acv_game_calls::f_00CF16D0
#define func_00D17F64 acv_game_calls::f_00D17F64
#define func_00D17F68 acv_game_calls::f_00D17F68
#define func_00D1A8A8 acv_game_calls::f_00D1A8A8
#define func_00D1AF14 acv_game_calls::f_00D1AF14
#define func_00DC3BF8 acv_game_calls::f_00DC3BF8
#define func_00DC9EC8 acv_game_calls::f_00DC9EC8
#define func_00DCA0AC acv_game_calls::f_00DCA0AC
#define func_00DCA2FC acv_game_calls::f_00DCA2FC
#define func_00FA5B0C acv_game_calls::f_00FA5B0C
#define func_00FA5B10 acv_game_calls::f_00FA5B10
#define func_00FCF1E8 acv_game_calls::f_00FCF1E8
#define func_01000440 acv_game_calls::f_01000440
#define func_0102BA48 acv_game_calls::f_0102BA48
#define func_0102BAC4 acv_game_calls::f_0102BAC4
#define func_0102BD74 acv_game_calls::f_0102BD74
#define func_0102BDF0 acv_game_calls::f_0102BDF0
#define func_0102FD9C acv_game_calls::f_0102FD9C
#define func_0102FFC8 acv_game_calls::f_0102FFC8
#define func_010A3048 acv_game_calls::f_010A3048
#define func_010A3098 acv_game_calls::f_010A3098
#define func_010A3910 acv_game_calls::f_010A3910
#define func_010D3640 acv_game_calls::f_010D3640
#define func_0117ABE0 acv_game_calls::f_0117ABE0
#define func_0117AE68 acv_game_calls::f_0117AE68
#define func_011ABD60 acv_game_calls::f_011ABD60
#define func_011AC518 acv_game_calls::f_011AC518
#define func_011C6BC4 acv_game_calls::f_011C6BC4
#define func_016F3730 acv_game_calls::f_016F3730
#define func_016F4F2C acv_game_calls::f_016F4F2C
#define func_016F6FC8 acv_game_calls::f_016F6FC8
#define func_016F7020 acv_game_calls::f_016F7020
#define func_016F704C acv_game_calls::f_016F704C
#define func_016F7078 acv_game_calls::f_016F7078
#define func_018B3730 acv_game_calls::f_018B3730
#endif /* PS3_GAME_SPLIT */
#endif /* __cplusplus */

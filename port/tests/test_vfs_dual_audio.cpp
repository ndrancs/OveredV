/*
 * OveredV Multi-SKU Independent Voice-Dub vs Text-Subtitle VFS Selector Tests (#66)
 *
 * Verifies:
 *   1. Clean VFS mounting of selected voice FEV/FSB/PAM banks alongside selected
 *      text/subtitle FMG binders and CJK/Hangul/JP font tables across ACV and ACVD
 *      while isolating BGM, weapon SFX, DRB layouts, keyguide, and regulations.
 *   2. Graceful fallback to native primary disc audio/text when secondary SKU
 *      assets are unconfigured, missing, wrong-title (ACVD vs ACV), wrong-region
 *      (US disc for JP voice), symlinked, or have truncated/invalid container magic,
 *      as well as per-file fallback when individual FMGs or FSBs are absent.
 *   3. Online OVERED parity: dual-audio/subtitle routing remains safe and active
 *      under PS3_MOD_LOCKOUT=1 without tripping modded_or_devtools lockout.
 */

#include "acv_config.h"
#include "ps3emu/vfs_lang_router.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::map<std::string, std::string> g_env_mirror;

extern "C" void ps3_setenv(const char* name, const char* value)
{
    if (!name) return;
    const char* v = value ? value : "";
    g_env_mirror[name] = v;
#ifdef _WIN32
    _putenv_s(name, v);
#else
    if (*v) setenv(name, v, 1);
    else unsetenv(name);
#endif
}

extern "C" int rsx_vkd3d_list_adapters(char (*names)[128], int max_names)
{
    (void)names;
    (void)max_names;
    return 0;
}

extern "C" int cellAudio_host_list_devices(char (*names)[128], int max_names)
{
    (void)names;
    (void)max_names;
    return 0;
}

static void write_bytes(const fs::path& p, const std::string& content)
{
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    assert(out.good());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    assert(out.good());
}

static std::string read_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/* Build a minimal standards-compliant binary PS3 PARAM.SFO ("\0PSF") containing TITLE_ID. */
static std::string make_binary_param_sfo(const std::string& title_id)
{
    std::string out(64, '\0');
    out[0] = '\0'; out[1] = 'P'; out[2] = 'S'; out[3] = 'F';
    out[4] = 0x01; out[5] = 0x01; /* version 1.1 */
    /* key_table_offset = 36 (0x24), data_table_offset = 48 (0x30), count = 1 */
    out[8]  = 36;
    out[12] = 48;
    out[16] = 1;
    /* Index entry 0 @ offset 20 (16 bytes): koff=0, fmt=0x0204 (UTF-8), len=10, maxlen=16, doff=0 */
    out[20] = 0; out[21] = 0;
    out[22] = 0x04; out[23] = 0x02;
    out[24] = 10;
    out[28] = 16;
    out[32] = 0;
    const char* key = "TITLE_ID";
    std::memcpy(&out[36], key, std::strlen(key) + 1);
    std::memcpy(&out[48], title_id.data(), std::min<size_t>(title_id.size(), 15));
    return out;
}

int main()
{
    std::printf("Running Multi-SKU Dual-Audio & Text/Subtitle VFS Selector tests (#66)...\n");

    const fs::path tmp = fs::temp_directory_path() / "overedv_test_vfs_dual_audio_66";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);

    for (const char* k : {
             "PS3_MOD_LOCKOUT", "PS3_MOD_OVERLAY_DIRS", "PS3_VFS_ROOT",
             "PS3_SYSUTIL_LANG", "PS3_VFS_BASE_LANG", "PS3_VFS_TEXT_LANG",
             "PS3_VFS_TEXT_ROOT", "PS3_VFS_VOICE_ROOT", "ACV_LAUNCHER_VFS_LANG",
             "RPCN_HOST", "RPCN_SERVER", "ACV_WORLD_SERVER", "PSNR_SERVER" }) {
        ps3_setenv(k, "");
    }

    /* 1. Seed Primary US ACV Disc (BLUS30516) with EN audio + EN/JP/CN FMGs & fonts. */
    const fs::path us_acv = tmp / "us_blus30516";
    const fs::path us_usr = us_acv / "PS3_GAME" / "USRDIR";
    write_bytes(us_acv / "PS3_GAME" / "PARAM.SFO", make_binary_param_sfo("BLUS30516"));
    write_bytes(us_usr / "regulation.bnd", "US_REGULATION_103");
    write_bytes(us_usr / "sound" / "acv_voice.fev", "FEV1_US_MASTER_VOICE");
    write_bytes(us_usr / "sound" / "acv_voice_stationary.fev", "FEV1_US_GARAGE_VOICE");
    write_bytes(us_usr / "sound" / "acv_voice_ch00.fev", "FEV1_US_STORY00_VOICE");
    write_bytes(us_usr / "sound" / "voice.fsb", "FSB4_US_VOICE_SAMPLES");
    write_bytes(us_usr / "sound" / "chief.fsb", "FSB4_US_CHIEF_SAMPLES");
    write_bytes(us_usr / "sound" / "carol.fsb", "FSB4_US_CAROL_SAMPLES");
    write_bytes(us_usr / "sound" / "bgm.fsb", "FSB4_US_BGM");
    write_bytes(us_usr / "sound" / "se_weapon.fsb", "FSB4_US_SFX_WEAPON");
    write_bytes(us_usr / "sound" / "acv_se_ac.fev", "FEV1_US_SFX_AC");
    write_bytes(us_usr / "movie" / "jp" / "chap00_movie.pam", "PAMF_US_CHAP00");

    write_bytes(us_usr / "lang" / "en" / "menu" / "assemble.drb", "DRB_US_ASSEMBLE");
    write_bytes(us_usr / "lang" / "en" / "param" / "missioninfo.bin", "PARAM_US_MISSION");
    write_bytes(us_usr / "lang" / "en" / "system" / "keyguide.bin", "KEYGUIDE_US_CROSS");
    write_bytes(us_usr / "lang" / "en" / "text" / "menu" / "menu.fmg", "FMG_EN_MENU");
    write_bytes(us_usr / "lang" / "en" / "text" / "mission" / "m0000.fmg", "FMG_EN_STORY00");
    write_bytes(us_usr / "lang" / "en" / "text" / "partsname_en.fmg", "FMG_EN_PARTSNAME");
    write_bytes(us_usr / "lang" / "en" / "text" / "only_in_en.fmg", "FMG_EN_EXCLUSIVE");
    write_bytes(us_usr / "lang" / "cn" / "text" / "menu" / "menu.fmg", "FMG_CN_ON_US_DISC");
    write_bytes(us_usr / "lang" / "cn" / "text" / "partsname_cn.fmg", "FMG_CN_PARTSNAME");
    write_bytes(us_usr / "lang" / "jp" / "text" / "menu" / "menu.fmg", "FMG_JP_ON_US_DISC");
    write_bytes(us_usr / "lang" / "jp" / "text" / "partsname_jp.fmg", "FMG_JP_PARTS_ON_US");
    write_bytes(us_usr / "font" / "fontdef.xml", "XML_FONTDEF_DEFAULT");
    write_bytes(us_usr / "font" / "fontdef_c.xml", "XML_FONTDEF_CHINESE");
    write_bytes(us_usr / "font_international" / "c1" / "c1.ccm", "CCM_CJK_TRAD");

    /* 2. Seed Secondary JP ACV Disc (BLJM60378) with JP voice banks + corrupted chief.fsb test case. */
    const fs::path jp_acv = tmp / "jp_bljm60378";
    const fs::path jp_usr = jp_acv / "PS3_GAME" / "USRDIR";
    write_bytes(jp_acv / "PS3_GAME" / "PARAM.SFO", make_binary_param_sfo("BLJM60378"));
    write_bytes(jp_usr / "sound" / "acv_voice.fev", "FEV1_JP_MASTER_VOICE");
    write_bytes(jp_usr / "sound" / "acv_voice_stationary.fev", "FEV1_JP_GARAGE_VOICE");
    write_bytes(jp_usr / "sound" / "acv_voice_ch00.fev", "FEV1_JP_STORY00_VOICE");
    write_bytes(jp_usr / "sound" / "voice.fsb", "FSB4_JP_VOICE_SAMPLES");
    write_bytes(jp_usr / "sound" / "chief.fsb", "BAD!_CORRUPT_HEADER"); /* must fall back per-file to US! */
    /* carol.fsb intentionally absent on jp_acv -> must fall back per-file to US! */
    write_bytes(jp_usr / "sound" / "bgm.fsb", "FSB4_JP_BGM_SHOULD_NOT_MOUNT");
    write_bytes(jp_usr / "sound" / "se_weapon.fsb", "FSB4_JP_SFX_SHOULD_NOT_MOUNT");
    write_bytes(jp_usr / "movie" / "jp" / "chap00_movie.pam", "PAMF_JP_CHAP00");
    write_bytes(jp_usr / "lang" / "jp" / "text" / "menu" / "menu.fmg", "FMG_JP_FROM_BLJM_DISC");
    write_bytes(jp_usr / "lang" / "jp" / "text" / "mission" / "m0000.fmg", "FMG_JP_STORY00_BLJM");
    write_bytes(jp_usr / "lang" / "jp" / "text" / "partsname_jp.fmg", "FMG_JP_PARTS_BLJM");

    /* 3. Seed Secondary JP ACVD Disc (BLJM61014) to verify cross-title mismatch rejection & ACVD routing. */
    const fs::path us_acvd = tmp / "us_blus31194";
    const fs::path us_vd_usr = us_acvd / "PS3_GAME" / "USRDIR";
    write_bytes(us_acvd / "PS3_GAME" / "PARAM.SFO", make_binary_param_sfo("BLUS31194"));
    write_bytes(us_vd_usr / "sound" / "acv2_voice.fev", "FEV1_US_VD_VOICE");
    write_bytes(us_vd_usr / "sound" / "acv2_com_05.fev", "FEV1_US_VD_COM05");
    write_bytes(us_vd_usr / "sound" / "voice.fsb", "FSB4_US_VD_VOICE");
    write_bytes(us_vd_usr / "sound" / "ai_00.fsb", "FSB4_US_VD_UNAC00");
    write_bytes(us_vd_usr / "lang" / "en" / "text" / "ai" / "aisys.fmg", "FMG_EN_VD_AISYS");
    write_bytes(us_vd_usr / "lang" / "cn" / "text" / "ai" / "aisys.fmg", "FMG_CN_VD_AISYS");
    write_bytes(us_vd_usr / "font" / "fontdef.xml", "XML_VD_SINGLE_FONTDEF");
    write_bytes(us_vd_usr / "font" / "j1_16_ext" / "j1_16_ext.ccm", "CCM_VD_LATIN_EXT");
    write_bytes(us_vd_usr / "font" / "c1_ext" / "c1_ext.ccm", "CCM_VD_CN_EXT");
    write_bytes(us_vd_usr / "font" / "j1_16" / "j1_16.ccm", "CCM_VD_JP_KANJI");

    const fs::path jp_acvd = tmp / "jp_bljm61014";
    const fs::path jp_vd_usr = jp_acvd / "PS3_GAME" / "USRDIR";
    write_bytes(jp_acvd / "PS3_GAME" / "PARAM.SFO", make_binary_param_sfo("BLJM61014"));
    write_bytes(jp_vd_usr / "sound" / "acv2_voice.fev", "FEV1_JP_VD_VOICE");
    write_bytes(jp_vd_usr / "sound" / "acv2_com_05.fev", "FEV1_JP_VD_COM05");
    write_bytes(jp_vd_usr / "sound" / "voice.fsb", "FSB4_JP_VD_VOICE");
    write_bytes(jp_vd_usr / "sound" / "ai_00.fsb", "FSB4_JP_VD_UNAC00");

    /* 4. Initialize LauncherConfig + acv_paths.env / acvd_paths.env */
    const fs::path savedata_dir = tmp / "gamedata" / "savedata";
    const fs::path vd_savedata_dir = tmp / "acvd" / "gamedata" / "savedata";
    fs::create_directories(savedata_dir);
    fs::create_directories(vd_savedata_dir);
    write_bytes(tmp / "gamedata" / "acv_paths.env",
                "export PS3_VFS_ROOT=\"" + us_acv.string() + "\"\n");
    write_bytes(tmp / "acvd" / "gamedata" / "acvd_paths.env",
                "export PS3_VFS_ROOT=\"" + us_acvd.string() + "\"\n");

    acv::LauncherConfig cfg;
    acv::config_init(cfg, savedata_dir.string().c_str());

    auto check_route = [&](const fs::path& prim_usr, const char* guest_rel) -> std::string {
        const std::string gpath = std::string("/dev_bdvd/PS3_GAME/USRDIR/") + guest_rel;
        const fs::path prim_file = prim_usr / guest_rel;
        char io_host[1024];
        std::snprintf(io_host, sizeof(io_host), "%s", prim_file.string().c_str());
        (void)ps3_vfs_resolve_lang_router(gpath.c_str(), io_host, sizeof(io_host));
        return read_bytes(io_host);
    };

    /* ---- Case A: JP Voice (BLJM60378) + EN Subtitles (BLUS30516) ---- */
    cfg.acv_voice_language = "jp";
    cfg.acv_text_language = "en";
    cfg.acv_secondary_disc_path = jp_acv.string();
    const auto plan_a = acv::resolve_dual_audio_mount_plan(cfg);
    assert(plan_a.secondary.valid && plan_a.secondary.detected_serial == "BLJM60378");
    assert(plan_a.voice_routed && !plan_a.voice_fell_back);
    assert(!plan_a.text_routed && !plan_a.text_fell_back);
    acv::config_apply_env(cfg);
    assert(g_env_mirror["PS3_VFS_VOICE_ROOT"] == jp_acv.string());
    assert(g_env_mirror["PS3_VFS_TEXT_LANG"].empty());

    /* Garage & Story voice banks + PAM cutscenes route to BLJM60378 */
    assert(check_route(us_usr, "sound/acv_voice_stationary.fev") == "FEV1_JP_GARAGE_VOICE");
    assert(check_route(us_usr, "sound/acv_voice_ch00.fev") == "FEV1_JP_STORY00_VOICE");
    assert(check_route(us_usr, "sound/voice.fsb") == "FSB4_JP_VOICE_SAMPLES");
    assert(check_route(us_usr, "movie/jp/chap00_movie.pam") == "PAMF_JP_CHAP00");
    /* Corrupted chief.fsb & missing carol.fsb fall back per-file to primary US disc! */
    assert(check_route(us_usr, "sound/chief.fsb") == "FSB4_US_CHIEF_SAMPLES");
    assert(check_route(us_usr, "sound/carol.fsb") == "FSB4_US_CAROL_SAMPLES");
    /* BGM, SFX, regulation, and EN FMGs remain untouched on primary US disc! */
    assert(check_route(us_usr, "sound/bgm.fsb") == "FSB4_US_BGM");
    assert(check_route(us_usr, "sound/se_weapon.fsb") == "FSB4_US_SFX_WEAPON");
    assert(check_route(us_usr, "sound/acv_se_ac.fev") == "FEV1_US_SFX_AC");
    assert(check_route(us_usr, "regulation.bnd") == "US_REGULATION_103");
    assert(check_route(us_usr, "lang/en/text/menu/menu.fmg") == "FMG_EN_MENU");
    assert(check_route(us_usr, "lang/en/text/mission/m0000.fmg") == "FMG_EN_STORY00");

    /* ---- Case B: EN Voice + Traditional Chinese (cn) Subtitles & CJK Font (no secondary disc needed!) ---- */
    cfg.acv_voice_language = "en";
    cfg.acv_text_language = "cn";
    cfg.acv_secondary_disc_path.clear();
    const auto plan_b = acv::resolve_dual_audio_mount_plan(cfg);
    assert(!plan_b.voice_routed && !plan_b.voice_fell_back);
    assert(plan_b.text_routed && !plan_b.text_fell_back);
    acv::config_apply_env(cfg);
    assert(g_env_mirror["PS3_VFS_VOICE_ROOT"].empty());
    assert(g_env_mirror["PS3_VFS_TEXT_LANG"] == "cn");

    assert(check_route(us_usr, "sound/voice.fsb") == "FSB4_US_VOICE_SAMPLES");
    assert(check_route(us_usr, "lang/en/text/menu/menu.fmg") == "FMG_CN_ON_US_DISC");
    assert(check_route(us_usr, "lang/en/text/partsname_en.fmg") == "FMG_CN_PARTSNAME");
    /* Missing file in lang/cn/text/ falls back per-file to lang/en/text/! */
    assert(check_route(us_usr, "lang/en/text/only_in_en.fmg") == "FMG_EN_EXCLUSIVE");
    /* ACV fontdef.xml -> fontdef_c.xml + font/c1/c1.ccm -> font_international/c1/c1.ccm */
    assert(check_route(us_usr, "font/fontdef.xml") == "XML_FONTDEF_CHINESE");
    assert(check_route(us_usr, "font/c1/c1.ccm") == "CCM_CJK_TRAD");
    /* DRB layouts, mission params, and keyguide stay strictly on lang/en/! */
    assert(check_route(us_usr, "lang/en/menu/assemble.drb") == "DRB_US_ASSEMBLE");
    assert(check_route(us_usr, "lang/en/param/missioninfo.bin") == "PARAM_US_MISSION");
    assert(check_route(us_usr, "lang/en/system/keyguide.bin") == "KEYGUIDE_US_CROSS");

    /* ---- Case C: JP Voice + JP Subtitles with BLJM60378 secondary disc ---- */
    cfg.acv_voice_language = "jp";
    cfg.acv_text_language = "jp";
    cfg.acv_secondary_disc_path = jp_acv.string();
    acv::config_apply_env(cfg);
    assert(check_route(us_usr, "sound/acv_voice_stationary.fev") == "FEV1_JP_GARAGE_VOICE");
    assert(check_route(us_usr, "lang/en/text/menu/menu.fmg") == "FMG_JP_FROM_BLJM_DISC");
    assert(check_route(us_usr, "lang/en/text/mission/m0000.fmg") == "FMG_JP_STORY00_BLJM");
    assert(check_route(us_usr, "lang/en/text/partsname_en.fmg") == "FMG_JP_PARTS_BLJM");

    /* ---- Case D: Graceful Fallback on Missing / Wrong-Title / Wrong-Region / Symlink ---- */
    /* D1: Missing path */
    cfg.acv_secondary_disc_path = (tmp / "does_not_exist").string();
    const auto fb_missing = acv::resolve_dual_audio_mount_plan(cfg);
    assert(fb_missing.voice_fell_back && fb_missing.effective_vfs_voice_root.empty());
    acv::config_apply_env(cfg);
    assert(g_env_mirror["PS3_VFS_VOICE_ROOT"].empty());
    assert(check_route(us_usr, "sound/voice.fsb") == "FSB4_US_VOICE_SAMPLES");

    /* D2: Cross-title mismatch (ACVD BLJM61014 passed to ACV!) */
    cfg.acv_secondary_disc_path = jp_acvd.string();
    const auto fb_wrong_title = acv::resolve_dual_audio_mount_plan(cfg);
    assert(fb_wrong_title.secondary.wrong_title && !fb_wrong_title.secondary.valid);
    assert(fb_wrong_title.voice_fell_back && fb_wrong_title.effective_vfs_voice_root.empty());

    /* D3: Region mismatch (US BLUS30516 passed as secondary when requesting JP voice!) */
    cfg.acv_secondary_disc_path = us_acv.string();
    const auto fb_wrong_region = acv::resolve_dual_audio_mount_plan(cfg);
    assert(fb_wrong_region.voice_fell_back && fb_wrong_region.effective_vfs_voice_root.empty());

    /* D4: Absent text language on both discs (e.g. "kr" not seeded in tmp) -> falls back to native EN */
    cfg.acv_voice_language = "auto";
    cfg.acv_text_language = "kr";
    cfg.acv_secondary_disc_path.clear();
    const auto fb_missing_text = acv::resolve_dual_audio_mount_plan(cfg);
    assert(fb_missing_text.text_fell_back && fb_missing_text.effective_vfs_text_lang.empty());

#ifndef _WIN32
    /* D5: Symlinked secondary disc root refused on POSIX */
    const fs::path sym_disc = tmp / "symlink_bljm";
    fs::create_directory_symlink(jp_acv, sym_disc, ec);
    cfg.acv_voice_language = "jp";
    cfg.acv_text_language = "en";
    cfg.acv_secondary_disc_path = sym_disc.string();
    const auto fb_sym = acv::resolve_dual_audio_mount_plan(cfg);
    assert(!fb_sym.secondary.valid && fb_sym.voice_fell_back);
#endif

    /* ---- Case E: ACVD Per-Title Config Isolation, Font Routing & INI Round-Trip ---- */
    cfg.acv_voice_language = "jp";
    cfg.acv_text_language = "cn";
    cfg.acv_secondary_disc_path = jp_acv.string();
    cfg.acvd_voice_language = "jp";
    cfg.acvd_text_language = "cn";
    cfg.acvd_secondary_disc_path = jp_acvd.string();
    assert(acv::config_save(cfg));

    acv::LauncherConfig reloaded;
    acv::config_init(reloaded, savedata_dir.string().c_str());
    assert(reloaded.acv_voice_language == "jp" && reloaded.acv_text_language == "cn");
    assert(reloaded.acvd_voice_language == "jp" && reloaded.acvd_text_language == "cn");
    assert(reloaded.acv_secondary_disc_path == jp_acv.string());
    assert(reloaded.acvd_secondary_disc_path == jp_acvd.string());

    acv::config_set_save_title(reloaded, true);
    const auto vd_plan = acv::resolve_dual_audio_mount_plan(reloaded);
    assert(vd_plan.is_acvd && vd_plan.voice_routed && vd_plan.text_routed);
    acv::config_apply_env(reloaded);
    assert(check_route(us_vd_usr, "sound/acv2_com_05.fev") == "FEV1_JP_VD_COM05");
    assert(check_route(us_vd_usr, "sound/ai_00.fsb") == "FSB4_JP_VD_UNAC00");
    assert(check_route(us_vd_usr, "lang/en/text/ai/aisys.fmg") == "FMG_CN_VD_AISYS");
    /* ACVD single fontdef.xml stays on fontdef.xml while j1_16_ext routes to c1_ext! */
    assert(check_route(us_vd_usr, "font/fontdef.xml") == "XML_VD_SINGLE_FONTDEF");
    assert(check_route(us_vd_usr, "font/j1_16_ext/j1_16_ext.ccm") == "CCM_VD_CN_EXT");

    /* ---- Case F: Online OVERED Parity (Active under PS3_MOD_LOCKOUT=1, modded_or_devtools=false) ---- */
    acv::config_set_save_title(reloaded, false);
    reloaded.active_server_idx = static_cast<int>(acv::NetMode::Overed);
    reloaded.vfs_mods_enabled = true;
    acv::config_apply_env(reloaded);
    assert(g_env_mirror["PS3_MOD_LOCKOUT"] == "1");
    assert(check_route(us_usr, "sound/acv_voice_stationary.fev") == "FEV1_JP_GARAGE_VOICE");
    assert(check_route(us_usr, "lang/en/text/menu/menu.fmg") == "FMG_CN_ON_US_DISC");
    const auto att = acv::build_competitive_attestation(reloaded);
    assert(!att.modded_or_devtools);

    fs::remove_all(tmp, ec);
    std::printf("ALL MULTI-SKU DUAL-AUDIO & SUBTITLE VFS SELECTOR TESTS PASSED!\n");
    return 0;
}

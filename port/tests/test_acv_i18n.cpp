/*
 * OveredV Externalized UI String Table, Key Completeness & Live Hot-Swap Tests (#48, #49)
 */

#include "acv_i18n.h"
#include "acv_cjk_font.h"
#include "acv_config.h"
#include "acv_menu_tooltips.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

namespace fs = std::filesystem;

extern "C" void ps3_setenv(const char* name, const char* value)
{
    if (!name) return;
    const char* v = value ? value : "";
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

static bool is_valid_utf8_clean(const char* s)
{
    if (!s || !*s) return false;
    const char* p = s;
    while (*p) {
        const uint32_t cp = acv_utf8_next(&p);
        if (cp == 0u || cp == 0xFFFDu) return false;
    }
    return true;
}

static bool is_valid_key_format(const char* k)
{
    if (!k || !*k) return false;
    bool has_dot = false;
    for (const char* p = k; *p; ++p) {
        const char ch = *p;
        if (ch == '.') {
            if (p == k || p[1] == '\0' || p[1] == '.') return false;
            has_dot = true;
            continue;
        }
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) return false;
    }
    return has_dot;
}

static void test_table_key_completeness_and_zh_coverage()
{
    const size_t n = acv::i18n_entry_count();
    std::printf("Inspecting %zu externalized i18n entries...\n", n);
    assert(n >= 1800u);

    std::set<std::string> seen_keys;
    size_t zh_covered = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto e = acv::i18n_entry_at(i);
        assert(e.key != nullptr && is_valid_key_format(e.key));
        assert(seen_keys.insert(e.key).second && "Duplicate i18n key detected");
        assert(e.en != nullptr && is_valid_utf8_clean(e.en));

        if (std::strcmp(e.key, "internal.fallback.sentinel") == 0) {
            assert(e.zh_cn == nullptr);
            continue;
        }
        // Every non-sentinel UI key must have valid UTF-8 zh-CN coverage (#49 Criterion 2)
        assert(e.zh_cn != nullptr && is_valid_utf8_clean(e.zh_cn));
        ++zh_covered;
    }
    assert(zh_covered + 1u == n);

    // Instant English fallback check (#48 Criterion 1)
    bool used_fb = false;
    const char* fb = acv::i18n_lookup_for_locale(acv::UiLocale::ZhCn, "internal.fallback.sentinel", &used_fb);
    assert(used_fb && std::strcmp(fb, "OVEREDV") == 0);
    assert(std::strcmp(acv::i18n_tr_or("nonexistent.missing.key", "English Fallback"), "English Fallback") == 0);
}

static void test_live_hot_swap_and_ini_invariance()
{
    assert(acv::i18n_locale() == acv::UiLocale::En);
    assert(std::strcmp(acv::i18n_tr("hub.nav.options"), "OPTIONS") == 0);
    assert(std::strcmp(acv::i18n_ui("Windowed"), "Windowed") == 0);
    assert(std::strcmp(acv::i18n_ui("LIVE ON OVERED.LINK:  14 PILOTS ONLINE"),
                       "LIVE ON OVERED.LINK:  14 PILOTS ONLINE") == 0);

    // Hot-swap live to zh-CN without restart
    acv::i18n_set_locale(acv::UiLocale::ZhCn);
    assert(acv::i18n_locale() == acv::UiLocale::ZhCn);
    assert(std::strcmp(acv::i18n_tr("hub.nav.options"), "\xE9\x80\x89\xE9\xA1\xB9\xE8\xAE\xBE\xE7\xBD\xAE") == 0);
    assert(std::strcmp(acv::i18n_ui("Windowed"), "\xE7\xAA\x97\xE5\x8F\xA3\xE6\xA8\xA1\xE5\xBC\x8F") == 0);
    const char* dyn_zh = acv::i18n_ui("LIVE ON OVERED.LINK:  14 PILOTS ONLINE");
    assert(is_valid_utf8_clean(dyn_zh));
    assert(std::strstr(dyn_zh, "14") != nullptr);
    assert(std::strcmp(dyn_zh, "LIVE ON OVERED.LINK:  14 PILOTS ONLINE") != 0);

    // Verify acv_launcher.ini keys and build_bug_report_summary stay 100% locale-invariant English!
    const fs::path tmp = fs::temp_directory_path() / "overedv_test_i18n_ini_48";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "gamedata" / "savedata");

    acv::LauncherConfig cfg;
    acv::config_init(cfg, (tmp / "gamedata" / "savedata").string().c_str());
    assert(cfg.ui_language == "en");
    cfg.ui_language = "zh-CN";
    acv::config_set_window_mode(cfg, 1); // Borderless
    assert(acv::config_save(cfg));

    // Read raw INI text: keys and enum tokens must be pure ASCII English!
    std::string ini_raw;
    {
        std::ifstream f(cfg.ini_path, std::ios::binary);
        ini_raw.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
    assert(ini_raw.find("ui_language=zh-CN\n") != std::string::npos);
    assert(ini_raw.find("window_mode=borderless\n") != std::string::npos);
    for (unsigned char b : ini_raw) {
        assert(b < 0x80u && "INI config keys/values must stay locale-invariant ASCII");
    }

    // Bug report diagnostic summary must remain English even while UI locale is zh-CN
    const std::string bug = acv::build_bug_report_summary(cfg, "v0.9.13-beta", "Linux");
    assert(bug.find("Window=Borderless") != std::string::npos);

    acv::LauncherConfig reloaded;
    acv::config_init(reloaded, (tmp / "gamedata" / "savedata").string().c_str());
    assert(reloaded.ui_language == "zh-CN");
    fs::remove_all(tmp, ec);

    // Hot-swap back to English
    acv::i18n_set_locale(acv::UiLocale::En);
    assert(std::strcmp(acv::i18n_tr("hub.nav.options"), "OPTIONS") == 0);
    assert(std::strcmp(acv::i18n_ui("Windowed"), "Windowed") == 0);
}

static void test_all_tooltips_localized_in_zh_cn()
{
    acv::i18n_set_locale(acv::UiLocale::ZhCn);
    int checked = 0;
    size_t translated_titles = 0;
    for (int act = 1; act <= static_cast<int>(acv::ACT_CLEAR_SECONDARY_DISC); ++act) {
        const auto tip = acv::menu_action_tooltip(act, 0, false);
        if (!tip.valid()) continue;
        ++checked;
        const char* b = acv::i18n_ui(tip.badge);
        const char* t = acv::i18n_ui(tip.title);
        const char* l1 = acv::i18n_ui(tip.line1);
        const char* l2 = tip.line2 ? acv::i18n_ui(tip.line2) : "";
        assert(is_valid_utf8_clean(b));
        assert(is_valid_utf8_clean(t));
        assert(is_valid_utf8_clean(l1));
        if (l2[0] != '\0') assert(is_valid_utf8_clean(l2));
        if (std::strcmp(t, tip.title) != 0) ++translated_titles;
    }
    std::printf("Verified %d action tooltips in zh-CN (%zu localized titles).\n",
                checked, translated_titles);
    assert(checked >= 120);
    assert(translated_titles >= 115);
    acv::i18n_set_locale(acv::UiLocale::En);
}

int main()
{
    std::printf("Running OveredV i18n Table, Coverage & Live Hot-Swap tests (#48, #49)...\n");
    test_table_key_completeness_and_zh_coverage();
    test_live_hot_swap_and_ini_invariance();
    test_all_tooltips_localized_in_zh_cn();
    std::printf("ALL I18N & ZH-CN COVERAGE TESTS PASSED!\n");
    return 0;
}

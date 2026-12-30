#pragma once
/*
 * OveredV Externalized UI String Table & Live Language Selector (#48, #49)
 *
 * Provides O(1) key-addressed localization with instant English fallback for
 * Overed Hub, SDL2 Setup Wizard, tooltips, and the 4-page D3D12 in-game overlay,
 * while keeping acv_launcher.ini keys, CLI flags, and diagnostic logs
 * locale-invariant English.
 *
 * Simplified Chinese (zh-CN) translations contributed by @killstar5555 (#29)
 * and extended for v0.9.13+.
 */

#include <stddef.h>

namespace acv {

enum class UiLocale : int {
    En   = 0,
    ZhCn = 1,
};

struct I18nEntry {
    const char* key;
    const char* en;
    const char* zh_cn; /* nullptr or "" triggers automatic instant English fallback */
};

/* Canonical INI / BCP-47 locale tag ("en", "zh-CN"). */
const char* ui_locale_code(UiLocale loc);

/* Native self-localized display label ("English", "简体中文"). */
const char* ui_locale_display_name(UiLocale loc);

/* Parse INI / CLI / environment locale code (defaults to UiLocale::En). */
UiLocale parse_ui_locale(const char* code);

/* Step forward/backward across supported UI locales. */
UiLocale cycle_ui_locale(UiLocale cur, int dir = 1);

/* Thread-safe live active UI locale getter & hot-swap setters (no restart required). */
UiLocale i18n_locale();
void     i18n_set_locale(UiLocale loc);
void     i18n_set_locale_code(const char* code);

/* Key-addressed lookup with instant English fallback when a key is untranslated in active locale. */
const char* i18n_tr(const char* key);
const char* i18n_tr_or(const char* key, const char* fallback_en);
const char* i18n_lookup_for_locale(UiLocale loc, const char* key, bool* out_used_fallback = nullptr);

/* O(1) UI chrome & dynamic runtime banner translator (returns en_text untouched in UiLocale::En). */
const char* i18n_ui(const char* en_text);

/* Table introspection for CI key-completeness and zh-CN coverage verification. */
size_t    i18n_entry_count();
I18nEntry i18n_entry_at(size_t index);

} /* namespace acv */

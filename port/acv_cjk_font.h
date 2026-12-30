#pragma once
/*
 * OveredV Cross-Platform Dynamic Unicode / CJK Font Atlas & UTF-8 Layout (#47)
 *
 * Keeps the pre-baked Fira Sans SDF atlas (port/acv_font.h) for crisp ASCII
 * (< 128) and streams non-ASCII Unicode & CJK glyphs (>= 128) on demand into
 * a shared thread-safe 2048x1024 RGBA8 atlas (64x32 grid of 32x32 cells =
 * 2,047 cached glyphs with ring eviction and 32px dirty-band version tracking):
 *   - Windows 10/11: Win32 GDI (Microsoft YaHei UI / SimHei / Segoe UI), plus
 *     optional stb_truetype TTF/TTC/OTF override via OVEREDV_CJK_FONT.
 *   - Linux / SteamOS: zero-new-dependency stb_truetype v1.26 (CFF OpenType +
 *     TrueType Collection .ttc subfont selection) over mmap'd system CJK &
 *     Unicode fonts (Noto Sans CJK, Source Han Sans, WenQuanYi, DejaVu, etc.)
 *     or portable <data_dir>/fonts/.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACV_CJK_CELL      32
#define ACV_CJK_COLS      64
#define ACV_CJK_ROWS      32
#define ACV_CJK_MAX_SLOTS (ACV_CJK_COLS * ACV_CJK_ROWS) /* slots 1..2047; 0 = empty */
#define ACV_CJK_TEX_W     (ACV_CJK_COLS * ACV_CJK_CELL) /* 2048 */
#define ACV_CJK_TEX_H     (ACV_CJK_ROWS * ACV_CJK_CELL) /* 1024 */
#define ACV_CJK_FONT_PX   26
#define ACV_CJK_NOMINAL_H 16.0f

typedef struct AcvCjkGlyph {
    uint32_t cp;
    uint16_t slot;
    float    adv16;    /* Horizontal advance in px at scale=1.0 (nominal 16px height) */
    float    xoff16;   /* Left inset inside cell in px at scale=1.0 */
    float    draw_w16; /* Quad width in px at scale=1.0 */
    float    draw_h16; /* Quad height in px at scale=1.0 */
} AcvCjkGlyph;

/* Strict RFC 3629 UTF-8 bounded decoder.
 * Returns 0 when *pp >= end (or **pp == '\0' when end == NULL), or U+FFFD (0xFFFD)
 * on malformed, overlong, or UTF-16 surrogate sequences while advancing by 1 byte
 * so subsequent valid ASCII/UTF-8 bytes are never swallowed. */
static inline uint32_t acv_utf8_next_n(const char** pp, const char* end)
{
    if (!pp || !*pp) return 0u;
    const unsigned char* p = (const unsigned char*)(*pp);
    const unsigned char* lim = (const unsigned char*)end;
    if (lim && p >= lim) return 0u;
    const unsigned char b0 = *p;
    if (b0 == 0u) return 0u;
    if (b0 < 0x80u) {
        *pp = (const char*)(p + 1);
        return (uint32_t)b0;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if ((!lim || (lim - p) >= 2) && p[1] != 0u && (p[1] & 0xC0u) == 0x80u) {
            const uint32_t cp = (((uint32_t)(b0 & 0x1Fu)) << 6) | (uint32_t)(p[1] & 0x3Fu);
            if (cp >= 0x80u) {
                *pp = (const char*)(p + 2);
                return cp;
            }
        }
        *pp = (const char*)(p + 1);
        return 0xFFFDu;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if ((!lim || (lim - p) >= 3) && p[1] != 0u && p[2] != 0u &&
            (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
            const uint32_t cp = (((uint32_t)(b0 & 0x0Fu)) << 12) |
                                (((uint32_t)(p[1] & 0x3Fu)) << 6) |
                                 (uint32_t)(p[2] & 0x3Fu);
            if (cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu)) {
                *pp = (const char*)(p + 3);
                return cp;
            }
        }
        *pp = (const char*)(p + 1);
        return 0xFFFDu;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if ((!lim || (lim - p) >= 4) && p[1] != 0u && p[2] != 0u && p[3] != 0u &&
            (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
            const uint32_t cp = (((uint32_t)(b0 & 0x07u)) << 18) |
                                (((uint32_t)(p[1] & 0x3Fu)) << 12) |
                                (((uint32_t)(p[2] & 0x3Fu)) << 6) |
                                 (uint32_t)(p[3] & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                *pp = (const char*)(p + 4);
                return cp;
            }
        }
        *pp = (const char*)(p + 1);
        return 0xFFFDu;
    }
    *pp = (const char*)(p + 1);
    return 0xFFFDu;
}

static inline uint32_t acv_utf8_next(const char** pp)
{
    return acv_utf8_next_n(pp, NULL);
}

/* CJK ideographs, kana, hangul, and fullwidth forms permit inter-character line breaks. */
static inline int acv_is_cjk_breakable(uint32_t cp)
{
    return (cp >= 0x2E80u && cp <= 0x9FFFu) ||
           (cp >= 0xAC00u && cp <= 0xD7AFu) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE30u && cp <= 0xFE4Fu) ||
           (cp >= 0xFF00u && cp <= 0xFFEFu) ||
           (cp >= 0x20000u && cp <= 0x2FA1Fu);
}

/* Kinsoku closing punctuation that should remain attached to the preceding character
 * rather than starting a wrapped line on its own. */
static inline int acv_is_cjk_no_line_start(uint32_t cp)
{
    switch (cp) {
    case 0x3001u: /* 、 */
    case 0x3002u: /* 。 */
    case 0x3009u: /* 〉 */
    case 0x300Bu: /* 》 */
    case 0x300Du: /* 」 */
    case 0x300Fu: /* 』 */
    case 0x3011u: /* 】 */
    case 0x3015u: /* 〕 */
    case 0x2019u: /* ’ */
    case 0x201Du: /* ” */
    case 0x2026u: /* … */
    case 0xFF01u: /* ！ */
    case 0xFF09u: /* ） */
    case 0xFF0Cu: /* ， */
    case 0xFF0Eu: /* ． */
    case 0xFF1Au: /* ： */
    case 0xFF1Bu: /* ； */
    case 0xFF1Fu: /* ？ */
    case 0xFF3Du: /* ］ */
    case 0xFF5Du: /* ｝ */
        return 1;
    default:
        return 0;
    }
}

/* Kinsoku opening brackets/quotes that should attach to the following character
 * rather than sitting orphaned at the end of a wrapped line. */
static inline int acv_is_cjk_no_line_end(uint32_t cp)
{
    switch (cp) {
    case 0x2018u: /* ‘ */
    case 0x201Cu: /* “ */
    case 0x3008u: /* 〈 */
    case 0x300Au: /* 《 */
    case 0x300Cu: /* 「 */
    case 0x300Eu: /* 『 */
    case 0x3010u: /* 【 */
    case 0x3014u: /* 〔 */
    case 0xFF08u: /* （ */
    case 0xFF3Bu: /* ［ */
    case 0xFF5Bu: /* ｛ */
        return 1;
    default:
        return 0;
    }
}

/* Look up or rasterize a non-ASCII Unicode/CJK glyph (cp >= 128).
 * Returns 1 and populates *out_glyph on success, or 0 if no font covers cp. */
int acv_cjk_get_glyph(uint32_t cp, AcvCjkGlyph* out_glyph);

/* Exact horizontal advance in pixels for any Unicode codepoint (SDF ASCII < 128,
 * dynamic CJK/Unicode atlas >= 128, or '?' fallback). */
float acv_cjk_codepoint_advance(uint32_t cp, float scale);

/* Measure full UTF-8 string width in pixels at `scale` (matches acv_ui_text_width). */
float acv_cjk_measure_utf8(const char* text, float scale);

/* Monotonically increasing atlas mutation counter (0 when untouched/unavailable). */
uint32_t acv_cjk_version(void);

/* Per-32px-band mutation version (row in 0..ACV_CJK_ROWS-1) for hitch-free partial GPU uploads. */
uint32_t acv_cjk_row_version(int row);

/* Pointer to ACV_CJK_TEX_W * ACV_CJK_TEX_H * 4 bytes of straight-alpha white RGBA8 pixels. */
const uint8_t* acv_cjk_pixels(void);

/* Optional locale hint ("zh-CN", "zh-TW", "ja", "ko", "en") for .ttc Han-variant ranking. */
void acv_cjk_set_locale_hint(const char* locale_tag);

/* Explicitly load a .ttf / .ttc / .otf font file (for portable <data_dir>/fonts/ or CI tests).
 * Returns 1 on success, 0 on invalid/unreadable font file. */
int acv_cjk_load_font_file(const char* path);

/* Diagnostic summary of active CJK font backend (e.g. "stb_truetype:...ttc[2]" or "win32_gdi:..."). */
const char* acv_cjk_backend_info(void);

#ifdef __cplusplus
} /* extern "C" */

#include <string>
#include <string_view>
#include <vector>

namespace acv {

/* Truncate `s` to at most `max_bytes` without ever slicing inside a multi-byte UTF-8 sequence. */
inline std::string utf8_truncate_bytes(std::string_view s, size_t max_bytes)
{
    if (s.size() <= max_bytes) return std::string(s);
    const char* base = s.data();
    const char* end  = base + s.size();
    const char* p    = base;
    size_t good_len  = 0;
    while (p < end) {
        const char* prev = p;
        const unsigned char b0 = static_cast<unsigned char>(*p);
        size_t need = 1;
        if (b0 < 0x80u) need = 1;
        else if ((b0 & 0xE0u) == 0xC0u) need = 2;
        else if ((b0 & 0xF0u) == 0xE0u) need = 3;
        else if ((b0 & 0xF8u) == 0xF0u) need = 4;
        const uint32_t cp = acv_utf8_next_n(&p, end);
        (void)cp;
        const size_t next_len = static_cast<size_t>(p - base);
        if (next_len > max_bytes || static_cast<size_t>(p - prev) < need) break;
        good_len = next_len;
    }
    return std::string(s.substr(0, good_len));
}

/* Single-line UTF-8 ellipsis clipping that never splits multi-byte codepoints. */
template <typename MeasureFn>
inline std::string utf8_clip_ellipsis(std::string_view text,
                                      float scale,
                                      float max_w,
                                      MeasureFn&& measure)
{
    std::string flat(text);
    for (char& ch : flat) {
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
    }
    if (flat.empty() || scale <= 0.0f || max_w <= 0.0f) return flat;
    if (measure(flat.c_str(), scale) <= max_w + 0.5f) return flat;

    const float ell_w = measure("...", scale);
    if (max_w <= ell_w) return "...";

    std::string out;
    out.reserve(flat.size());
    const char* p   = flat.data();
    const char* end = p + flat.size();
    while (p < end) {
        const char* cp_start = p;
        (void)acv_utf8_next_n(&p, end);
        const size_t cp_len = static_cast<size_t>(p - cp_start);
        out.append(cp_start, cp_len);
        if (measure(out.c_str(), scale) + ell_w > max_w + 0.5f) {
            out.resize(out.size() - cp_len);
            break;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    out += "...";
    return out;
}

inline std::string utf8_clip_ellipsis(std::string_view text, float scale, float max_w)
{
    return utf8_clip_ellipsis(text, scale, max_w, acv_cjk_measure_utf8);
}

/* Input-box tail fitting ("..." + trailing visible UTF-8 codepoints) keeping cursor inside max_w. */
template <typename MeasureFn>
inline std::string utf8_tail_fit_ellipsis(std::string_view text,
                                          float scale,
                                          float max_w,
                                          MeasureFn&& measure)
{
    std::string flat(text);
    if (flat.empty() || scale <= 0.0f || max_w <= 0.0f) return flat;
    if (measure(flat.c_str(), scale) <= max_w + 0.5f) return flat;

    std::vector<size_t> offsets;
    const char* base = flat.data();
    const char* end  = base + flat.size();
    const char* p    = base;
    while (p < end) {
        offsets.push_back(static_cast<size_t>(p - base));
        (void)acv_utf8_next_n(&p, end);
    }
    for (size_t idx : offsets) {
        std::string cand = "..." + flat.substr(idx);
        if (measure(cand.c_str(), scale) <= max_w + 0.5f) {
            return cand;
        }
    }
    return "...";
}

inline std::string utf8_tail_fit_ellipsis(std::string_view text, float scale, float max_w)
{
    return utf8_tail_fit_ellipsis(text, scale, max_w, acv_cjk_measure_utf8);
}

/* Multi-line UTF-8 & CJK Kinsoku-aware word wrapper preserving explicit '\n' paragraphs. */
template <typename MeasureFn>
inline std::vector<std::string> utf8_wrap_lines(std::string_view text,
                                                float scale,
                                                float max_w,
                                                MeasureFn&& measure)
{
    std::vector<std::string> out;
    if (scale <= 0.0f || max_w <= 12.0f) {
        out.emplace_back(text);
        return out;
    }

    auto measure_slice = [&](const char* s, size_t len) -> float {
        std::string tmp(s, len);
        return measure(tmp.c_str(), scale);
    };

    auto emit_paragraph = [&](std::string_view para) {
        if (para.empty()) {
            out.emplace_back();
            return;
        }
        const char* base = para.data();
        const size_t n   = para.size();
        const char* end  = base + n;
        size_t pos       = 0;

        while (pos < n) {
            while (pos < n && para[pos] == ' ' && pos > 0) ++pos;
            if (pos >= n) break;

            size_t best_end   = pos;
            size_t last_break = std::string::npos;
            const char* p     = base + pos;

            while (p < end) {
                const size_t cp_start = static_cast<size_t>(p - base);
                const uint32_t cp     = acv_utf8_next_n(&p, end);
                const size_t cp_end   = static_cast<size_t>(p - base);

                if (cp_start > pos && measure_slice(base + pos, cp_end - pos) > max_w + 0.5f) {
                    break;
                }
                best_end = cp_end;

                /* Peek at following codepoint for Kinsoku closing-punctuation rule. */
                const char* peek_p = p;
                const uint32_t next_cp = (peek_p < end) ? acv_utf8_next_n(&peek_p, end) : 0u;

                if (cp == ' ') {
                    if (cp_start > pos) last_break = cp_start;
                } else if (cp == '/' || cp == '\\' || cp == '-' || cp == ':' || cp == ',') {
                    if (!acv_is_cjk_no_line_start(next_cp)) last_break = cp_end;
                } else if (acv_is_cjk_breakable(cp) && !acv_is_cjk_no_line_end(cp)) {
                    if (!acv_is_cjk_no_line_start(next_cp)) {
                        last_break = cp_end;
                    }
                }
            }

            if (best_end < n && last_break != std::string::npos && last_break > pos) {
                best_end = last_break;
            }
            if (best_end <= pos) {
                const char* step = base + pos;
                (void)acv_utf8_next_n(&step, end);
                best_end = static_cast<size_t>(step - base);
            }
            std::string seg(base + pos, best_end - pos);
            while (!seg.empty() && seg.back() == ' ') seg.pop_back();
            out.push_back(std::move(seg));
            pos = best_end;
        }
    };

    size_t start = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '\n') {
            size_t end = i;
            if (end > start && text[end - 1] == '\r') --end;
            emit_paragraph(text.substr(start, end - start));
            start = i + 1;
        }
    }
    return out;
}

inline std::vector<std::string> utf8_wrap_lines(std::string_view text, float scale, float max_w)
{
    return utf8_wrap_lines(text, scale, max_w, acv_cjk_measure_utf8);
}

} /* namespace acv */
#endif /* __cplusplus */

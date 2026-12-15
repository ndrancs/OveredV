/*
 * OveredV — Native ACV-themed Graphical First-Run Setup Wizard.
 *
 * Bundled inside OveredV-x86_64.AppImage (and Windows release zip) alongside the
 * clean-room OveredV host binary and scripts/overedv_builder.py.
 *
 * Uses only SDL2 + port/acv_font.h (zero GTK/Qt/WebView dependencies) with automatic
 * software-renderer fallback so setup runs reliably on any Linux desktop, Wayland,
 * X11, Steam Deck, or Windows machine.
 *
 * Exit codes:
 *   42  Setup complete / user clicked "LAUNCH OVEREDV" (AppRun execs OveredV)
 *    0  User closed the setup window normally
 *    1  Fatal initialization error
 */
#ifdef _WIN32
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define SDL_MAIN_HANDLED
#if defined(_WIN32) && defined(__clang__)
/* Prevent SDL2's legacy Clang-11 _m_prefetch fallback in SDL_endian.h from colliding
 * with Clang 19+/22's real _m_prefetch builtin. */
#  include <x86intrin.h>
#  ifndef __PRFCHWINTRIN_H
#    define __PRFCHWINTRIN_H
#  endif
#endif
#if __has_include(<SDL2/SDL.h>)
#  include <SDL2/SDL.h>
#  ifdef _WIN32
#    include <SDL2/SDL_syswm.h>
#  endif
#else
#  include <SDL.h>
#  ifdef _WIN32
#    include <SDL_syswm.h>
#  endif
#endif

#include "acv_font.h"
#include "acv_config.h"
#include "acv_update_archive.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kWinW = 1020;
constexpr int kWinH = 696;
constexpr int kExitLaunch = 42;

/* ACV v0.3.4 metallic palette (RGBA8888, aligned with port/acv_menu.cpp) */
constexpr uint32_t kColBg          = 0x070A0EFFu;
constexpr uint32_t kColBezelTop    = 0x161E28FFu;
constexpr uint32_t kColBezelBot    = 0x0C1118FFu;
constexpr uint32_t kColBorder      = 0x2F4154FFu;
constexpr uint32_t kColBorderHi    = 0x456078FFu;
constexpr uint32_t kColCyan        = 0x54D4F7FFu;
constexpr uint32_t kColCyanDim     = 0x2E748AFFu;
constexpr uint32_t kColTitleOrange = 0xF27C22FFu;
constexpr uint32_t kColGreen       = 0x4ED888FFu;
constexpr uint32_t kColRed         = 0xEF5C58FFu;
constexpr uint32_t kColAmber       = 0xF2B84BFFu;
constexpr uint32_t kColText        = 0xEBF2F7FFu;
constexpr uint32_t kColTextDim     = 0x92A8BCFFu;
constexpr uint32_t kColDisabled    = 0x1A212BFFu;

inline SDL_Color to_sdl_color(uint32_t rgba)
{
    return SDL_Color{
        static_cast<Uint8>((rgba >> 24) & 0xFFu),
        static_cast<Uint8>((rgba >> 16) & 0xFFu),
        static_cast<Uint8>((rgba >> 8) & 0xFFu),
        static_cast<Uint8>(rgba & 0xFFu),
    };
}

inline void set_col(SDL_Renderer* r, uint32_t rgba)
{
    SDL_SetRenderDrawColor(
        r,
        static_cast<Uint8>((rgba >> 24) & 0xFFu),
        static_cast<Uint8>((rgba >> 16) & 0xFFu),
        static_cast<Uint8>((rgba >> 8) & 0xFFu),
        static_cast<Uint8>(rgba & 0xFFu));
}

void fill_rect(SDL_Renderer* r, int x, int y, int w, int h, uint32_t rgba)
{
    if (w <= 0 || h <= 0) return;
    set_col(r, rgba);
    SDL_Rect rc{x, y, w, h};
    SDL_RenderFillRect(r, &rc);
}

void fill_grad_v(SDL_Renderer* r, int x, int y, int w, int h, uint32_t top_rgba, uint32_t bot_rgba)
{
    if (w <= 0 || h <= 0) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    const SDL_Color ct = to_sdl_color(top_rgba);
    const SDL_Color cb = to_sdl_color(bot_rgba);
    const float x0 = static_cast<float>(x);
    const float y0 = static_cast<float>(y);
    const float x1 = static_cast<float>(x + w);
    const float y1 = static_cast<float>(y + h);
    SDL_Vertex v[4] = {
        {{x0, y0}, ct, {0.0f, 0.0f}},
        {{x1, y0}, ct, {0.0f, 0.0f}},
        {{x1, y1}, cb, {0.0f, 0.0f}},
        {{x0, y1}, cb, {0.0f, 0.0f}},
    };
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(r, nullptr, v, 4, idx, 6);
#else
    fill_rect(r, x, y, w, h, top_rgba);
    (void)bot_rgba;
#endif
}

void fill_tri(SDL_Renderer* r, float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgba)
{
#if SDL_VERSION_ATLEAST(2, 0, 18)
    const SDL_Color c = to_sdl_color(rgba);
    SDL_Vertex v[3] = {
        {{x0, y0}, c, {0.0f, 0.0f}},
        {{x1, y1}, c, {0.0f, 0.0f}},
        {{x2, y2}, c, {0.0f, 0.0f}},
    };
    SDL_RenderGeometry(r, nullptr, v, 3, nullptr, 0);
#else
    (void)r; (void)x0; (void)y0; (void)x1; (void)y1; (void)x2; (void)y2; (void)rgba;
#endif
}

void draw_border(SDL_Renderer* r, int x, int y, int w, int h, uint32_t rgba)
{
    if (w <= 0 || h <= 0) return;
    set_col(r, rgba);
    SDL_Rect rc{x, y, w, h};
    SDL_RenderDrawRect(r, &rc);
}

void draw_brackets(SDL_Renderer* r, int x, int y, int w, int h, int arm, uint32_t rgba)
{
    fill_rect(r, x, y, arm, 2, rgba);
    fill_rect(r, x, y, 2, arm, rgba);
    fill_rect(r, x + w - arm, y, arm, 2, rgba);
    fill_rect(r, x + w - 2, y, 2, arm, rgba);
    fill_rect(r, x, y + h - 2, arm, 2, rgba);
    fill_rect(r, x, y + h - arm, 2, arm, rgba);
    fill_rect(r, x + w - arm, y + h - 2, arm, 2, rgba);
    fill_rect(r, x + w - 2, y + h - arm, 2, arm, rgba);
}

void draw_blueprint_grid(SDL_Renderer* r, int x, int y, int w, int h, int step = 32)
{
    for (int c = 1; c * step < w; ++c) {
        fill_rect(r, x + c * step, y, 1, h, (c % 4 == 0) ? 0x6AB8D418u : 0x6AB8D40Au);
    }
    for (int row = 1; row * step < h; ++row) {
        fill_rect(r, x, y + row * step, w, 1, (row % 4 == 0) ? 0x6AB8D418u : 0x6AB8D40Au);
    }
}

void draw_bevel_panel(SDL_Renderer* r, int x, int y, int w, int h, uint32_t border_col,
                      uint32_t left_accent = 0u)
{
    const int mid = std::max(2, h * 46 / 100);
    fill_grad_v(r, x, y, w, mid, 0x1D2631FFu, 0x121922FFu);
    fill_grad_v(r, x, y + mid, w, h - mid, 0x0C1118FFu, 0x131B24FFu);
    fill_rect(r, x + 1, y + 1, w - 2, 1, 0x8BA6BE2Eu);
    draw_border(r, x, y, w, h, border_col);
    if (left_accent != 0u) {
        fill_rect(r, x + 1, y + 1, 3, h - 2, left_accent);
    }
}

void draw_focus_frame(SDL_Renderer* r, int x, int y, int w, int h)
{
    draw_border(r, x - 2, y - 2, w + 4, h + 4, 0x9CF8FFFFu);
    draw_border(r, x - 3, y - 3, w + 6, h + 6, 0x54D4F766u);
    const float cy = static_cast<float>(y) + static_cast<float>(h) * 0.5f;
    fill_tri(r, static_cast<float>(x + 4), cy - 5.0f,
             static_cast<float>(x + 4), cy + 5.0f,
             static_cast<float>(x + 10), cy, kColTitleOrange);
}

/* Crisp metallic Armored Core V "V" emblem matching the v0.3.4 Launcher & overed.link */
void draw_acv_v_mark(SDL_Renderer* r, int x, int y, int sz, uint32_t col)
{
    const int mid = std::max(2, sz / 2);
    fill_grad_v(r, x, y, sz, mid, 0x1B2530FFu, 0x0E141BFFu);
    fill_grad_v(r, x, y + mid, sz, sz - mid, 0x080C12FFu, 0x121A24FFu);
    fill_rect(r, x + 1, y + 1, sz - 2, 1, 0xFFAE6838u);
    draw_border(r, x, y, sz, sz, 0xA8501AFFu);
    draw_brackets(r, x, y, sz, sz, std::max(6, sz / 6), kColTitleOrange);

    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fs = static_cast<float>(sz);
    const float top_y = fy + fs * 0.16f;
    const float bot_y = fy + fs * 0.85f;
    const float cx = fx + fs * 0.50f;
    const float outer_half = fs * 0.35f;
    const float stroke_w = fs * 0.13f;

    /* Subtle inner echo stroke */
    set_col(r, (col & 0xFFFFFF00u) | 0x44u);
    for (int py = static_cast<int>(top_y); py <= static_cast<int>(bot_y - fs * 0.08f); ++py) {
        const float t = (static_cast<float>(py) - top_y) / std::max(1.0f, (bot_y - fs * 0.08f) - top_y);
        const float ox = (outer_half * 0.72f) * (1.0f - t);
        SDL_RenderDrawPoint(r, static_cast<int>(std::round(cx - ox)), py);
        SDL_RenderDrawPoint(r, static_cast<int>(std::round(cx + ox)), py);
    }

    set_col(r, col);
    for (int py = static_cast<int>(top_y); py <= static_cast<int>(bot_y); ++py) {
        const float t = (static_cast<float>(py) - top_y) / std::max(1.0f, bot_y - top_y);
        const float ox = outer_half * (1.0f - t);
        const float lx0 = cx - ox;
        const float lx1 = lx0 + stroke_w;
        const float rx1 = cx + ox;
        const float rx0 = rx1 - stroke_w;
        if (lx1 >= rx0) {
            SDL_RenderDrawLine(r, static_cast<int>(std::round(lx0)), py,
                               static_cast<int>(std::round(rx1)), py);
        } else {
            SDL_RenderDrawLine(r, static_cast<int>(std::round(lx0)), py,
                               static_cast<int>(std::round(lx1)), py);
            SDL_RenderDrawLine(r, static_cast<int>(std::round(rx0)), py,
                               static_cast<int>(std::round(rx1)), py);
        }
    }
}

/* Decode precomputed Fira Sans SDF atlas (port/acv_font.h) into an SDL_Texture
 * for crisp, anti-aliased text rendering with zero external font files. */
class SdfFont {
public:
    bool init(SDL_Renderer* renderer)
    {
        renderer_ = renderer;
        constexpr int kCols = 16;
        constexpr int kRows = 6;
        constexpr int kTexW = kCols * ACV_FONT_CELL_W;
        constexpr int kTexH = kRows * ACV_FONT_CELL_H;
        std::vector<uint32_t> pixels(static_cast<size_t>(kTexW) * kTexH, 0u);

        for (int g = 0; g < ACV_FONT_COUNT; ++g) {
            const int gx = (g % kCols) * ACV_FONT_CELL_W;
            const int gy = (g / kCols) * ACV_FONT_CELL_H;
            for (int cy = 0; cy < ACV_FONT_CELL_H; ++cy) {
                for (int cx = 0; cx < ACV_FONT_CELL_W; ++cx) {
                    const uint8_t sdf = g_acv_font_sdf[g][cy * ACV_FONT_CELL_W + cx];
                    /* Crisp smoothstep around edge=128 */
                    float t = (static_cast<float>(sdf) - 122.0f) / 12.0f;
                    t = std::clamp(t, 0.0f, 1.0f);
                    float a = t * t * (3.0f - 2.0f * t);
                    const uint8_t alpha = static_cast<uint8_t>(std::round(a * 255.0f));
                    pixels[static_cast<size_t>(gy + cy) * kTexW + static_cast<size_t>(gx + cx)] =
                        (static_cast<uint32_t>(alpha) << 24) | 0x00FFFFFFu;
                }
            }
        }
        tex_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888,
                                 SDL_TEXTUREACCESS_STATIC, kTexW, kTexH);
        if (!tex_) return false;
        SDL_SetTextureBlendMode(tex_, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex_, SDL_ScaleModeLinear);
        SDL_UpdateTexture(tex_, nullptr, pixels.data(), kTexW * 4);
        return true;
    }

    ~SdfFont()
    {
        if (tex_) SDL_DestroyTexture(tex_);
    }

    float measure(const char* text, float scale) const
    {
        if (!text) return 0.0f;
        float w = 0.0f;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
            int idx = static_cast<int>(*p) - ACV_FONT_FIRST;
            if (idx < 0 || idx >= ACV_FONT_COUNT) idx = 0;
            w += (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * scale;
        }
        return w;
    }

    /* Word-wrap text into crisp lines that never shrink below `scale`, preserving '\n'. */
    std::vector<std::string> wrap(const std::string& text, float scale, float max_w) const
    {
        std::vector<std::string> out;
        if (max_w <= 16.0f) {
            out.push_back(text);
            return out;
        }
        auto emit_paragraph = [&](const std::string& para) {
            if (para.empty()) {
                out.emplace_back();
                return;
            }
            size_t pos = 0;
            const size_t n = para.size();
            while (pos < n) {
                while (pos < n && para[pos] == ' ' && pos > 0) ++pos;
                if (pos >= n) break;
                size_t best_end = pos;
                size_t last_break = std::string::npos;
                float cur_w = 0.0f;
                for (size_t i = pos; i < n; ++i) {
                    unsigned char ch = static_cast<unsigned char>(para[i]);
                    int idx = static_cast<int>(ch) - ACV_FONT_FIRST;
                    if (idx < 0 || idx >= ACV_FONT_COUNT) idx = 0;
                    const float adv = (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * scale;
                    if (cur_w + adv > max_w && i > pos) {
                        break;
                    }
                    cur_w += adv;
                    best_end = i + 1;
                    if (ch == ' ' || ch == '/' || ch == '\\' || ch == '-' || ch == ':' || ch == ',') {
                        last_break = (ch == ' ') ? i : (i + 1);
                    }
                }
                if (best_end < n && last_break != std::string::npos && last_break > pos) {
                    best_end = last_break;
                }
                if (best_end <= pos) best_end = pos + 1;
                std::string seg = para.substr(pos, best_end - pos);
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

    /* Draw single line, gently scaling down at most to 80% then truncating cleanly with "...". */
    void draw_clipped(float x, float y, float scale, uint32_t rgba, const std::string& text, float max_w) const
    {
        if (text.empty()) return;
        std::string flat = text;
        for (char& c : flat) {
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        }
        const float mw = measure(flat.c_str(), scale);
        if (max_w <= 0.0f || mw <= max_w) {
            draw(x, y, scale, rgba, flat.c_str());
            return;
        }
        const float min_scale = scale * 0.82f;
        if (measure(flat.c_str(), min_scale) <= max_w) {
            draw(x, y, scale, rgba, flat.c_str(), max_w);
            return;
        }
        const float ell_w = measure("...", min_scale);
        std::string trimmed;
        float w = 0.0f;
        for (unsigned char ch : flat) {
            int idx = static_cast<int>(ch) - ACV_FONT_FIRST;
            if (idx < 0 || idx >= ACV_FONT_COUNT) idx = 0;
            const float adv = (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * min_scale;
            if (w + adv + ell_w > max_w) break;
            w += adv;
            trimmed.push_back(static_cast<char>(ch));
        }
        trimmed += "...";
        draw(x, y, min_scale, rgba, trimmed.c_str());
    }

    void draw(float x, float y, float scale, uint32_t rgba, const char* text, float max_w = 0.0f) const
    {
        if (!tex_ || !text || !*text) return;
        float eff_scale = scale;
        if (max_w > 0.0f) {
            const float mw = measure(text, scale);
            if (mw > max_w && mw > 1.0f) {
                eff_scale = scale * (max_w / mw);
            }
        }
        SDL_SetTextureColorMod(
            tex_,
            static_cast<Uint8>((rgba >> 24) & 0xFFu),
            static_cast<Uint8>((rgba >> 16) & 0xFFu),
            static_cast<Uint8>((rgba >> 8) & 0xFFu));
        SDL_SetTextureAlphaMod(tex_, static_cast<Uint8>(rgba & 0xFFu));

        /* Nominal 16px height maps 24px inner cell -> cell draws at (32/16)*16 = 2*16*scale?
         * In acv_overlay_d3d12, ACV_FONT_CELL=32 with ACV_FONT_INNER=24 corresponds to
         * glyph height 16px at scale=1.0 -> cell_draw_px = 21.333f * scale, pad = 2.667f. */
        const float cell_px = (static_cast<float>(ACV_FONT_CELL_W) / 24.0f) * 16.0f * eff_scale;
        const float pad_px  = (static_cast<float>(ACV_FONT_PAD) / 24.0f) * 16.0f * eff_scale;
        float pen_x = x;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
            int idx = static_cast<int>(*p) - ACV_FONT_FIRST;
            if (idx < 0 || idx >= ACV_FONT_COUNT) idx = 0;
            const float adv = (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * eff_scale;
            if (idx != 0) {
                const float xoff = (static_cast<float>(g_acv_font_xoff16[idx]) / 16.0f) * eff_scale;
                SDL_Rect src{
                    (idx % 16) * ACV_FONT_CELL_W,
                    (idx / 16) * ACV_FONT_CELL_H,
                    ACV_FONT_CELL_W,
                    ACV_FONT_CELL_H
                };
                SDL_Rect dst{
                    static_cast<int>(std::round(pen_x - xoff)),
                    static_cast<int>(std::round(y - pad_px)),
                    static_cast<int>(std::round(cell_px)),
                    static_cast<int>(std::round(cell_px))
                };
                SDL_RenderCopy(renderer_, tex_, &src, &dst);
            }
            pen_x += adv;
        }
    }

private:
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* tex_ = nullptr;
};

void append_utf8_cp(std::string& out, uint32_t cp)
{
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

bool parse_hex4(const char* s, uint32_t& out)
{
    uint32_t v = 0;
    for (int k = 0; k < 4; ++k) {
        char c = s[k];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
        else return false;
    }
    out = v;
    return true;
}

/* Minimal strict JSON value extractor for our own overedv_builder.py --json lines */
std::string json_unescape(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            char n = raw[++i];
            if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else if (n == 't') out.push_back('\t');
            else if (n == 'b') out.push_back('\b');
            else if (n == 'f') out.push_back('\f');
            else if (n == '"' || n == '\\' || n == '/') out.push_back(n);
            else if (n == 'u' && i + 4 < raw.size()) {
                uint32_t code = 0;
                if (parse_hex4(raw.c_str() + i + 1, code)) {
                    i += 4;
                    /* Combine UTF-16 surrogate pair (\uD800..\uDBFF + \uDC00..\uDFFF) */
                    if (code >= 0xD800u && code <= 0xDBFFu &&
                        i + 6 < raw.size() && raw[i + 1] == '\\' && raw[i + 2] == 'u') {
                        uint32_t lo = 0;
                        if (parse_hex4(raw.c_str() + i + 3, lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                            code = 0x10000u + (((code - 0xD800u) << 10) | (lo - 0xDC00u));
                            i += 6;
                        }
                    }
                    append_utf8_cp(out, code);
                } else {
                    i += 4;
                }
            } else {
                out.push_back(n);
            }
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

bool json_find_key_value_span(const std::string& obj, const std::string& key, size_t& val_pos)
{
    const std::string needle = "\"" + key + "\"";
    int depth = 0;
    bool in_str = false;
    for (size_t i = 0; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') {
            if (depth == 1 && obj.compare(i, needle.size(), needle) == 0) {
                size_t p = i + needle.size();
                while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t')) ++p;
                if (p < obj.size() && obj[p] == ':') {
                    ++p;
                    while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t')) ++p;
                    val_pos = p;
                    return true;
                }
            }
            in_str = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        }
    }
    return false;
}

std::string json_get_object(const std::string& obj, const std::string& key)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size() || obj[p] != '{') return "";
    int depth = 0;
    bool in_str = false;
    for (size_t i = p; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '{') ++depth;
        else if (c == '}') {
            if (--depth == 0) return obj.substr(p, i - p + 1);
        }
    }
    return "";
}

std::string json_get_string(const std::string& obj, const std::string& key, const std::string& def = "")
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size() || obj[p] != '"') return def;
    size_t i = p + 1;
    for (; i < obj.size(); ++i) {
        if (obj[i] == '\\') { ++i; continue; }
        if (obj[i] == '"') return json_unescape(obj.substr(p + 1, i - (p + 1)));
    }
    return def;
}

bool json_get_bool(const std::string& obj, const std::string& key, bool def = false)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size()) return def;
    if (obj.compare(p, 4, "true") == 0) return true;
    if (obj.compare(p, 5, "false") == 0) return false;
    return def;
}

double json_get_number(const std::string& obj, const std::string& key, double def = 0.0)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size()) return def;
    if (obj.compare(p, 4, "null") == 0) return def;
    /* Locale-independent ASCII JSON number parser (immune to comma-decimal LC_NUMERIC). */
    const char* s = obj.c_str() + p;
    bool neg = false;
    if (*s == '-') { neg = true; ++s; }
    else if (*s == '+') { ++s; }
    double val = 0.0;
    bool have_digits = false;
    while (*s >= '0' && *s <= '9') {
        val = val * 10.0 + static_cast<double>(*s - '0');
        have_digits = true;
        ++s;
    }
    if (*s == '.') {
        ++s;
        double frac = 0.1;
        while (*s >= '0' && *s <= '9') {
            val += static_cast<double>(*s - '0') * frac;
            frac *= 0.1;
            have_digits = true;
            ++s;
        }
    }
    if (!have_digits) return def;
    if (*s == 'e' || *s == 'E') {
        ++s;
        bool eneg = false;
        if (*s == '-') { eneg = true; ++s; }
        else if (*s == '+') { ++s; }
        int exp_v = 0;
        while (*s >= '0' && *s <= '9') {
            exp_v = std::min(308, exp_v * 10 + (*s - '0'));
            ++s;
        }
        val *= std::pow(10.0, eneg ? -exp_v : exp_v);
    }
    return neg ? -val : val;
}

#ifdef _WIN32
std::wstring utf8_to_wide(const std::string& s)
{
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8(const std::wstring& w)
{
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

/* Exact Windows CommandLineToArgvW quoting (handles spaces, quotes, and trailing backslashes) */
std::wstring quote_win_arg_w(const std::wstring& a)
{
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            bs++;
        } else if (c == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            if (bs) { out.append(bs, L'\\'); bs = 0; }
            out.push_back(c);
        }
    }
    if (bs) out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

/* Always keep UI/CLI strings UTF-8 and convert via wide paths on Windows so non-ASCII
 * user folders (e.g. Japanese usernames / portable directories) never corrupt under ACP. */
inline std::filesystem::path u8_path(const std::string& s)
{
#ifdef _WIN32
    return std::filesystem::path(utf8_to_wide(s));
#else
    return std::filesystem::path(s);
#endif
}

inline std::string path_u8(const std::filesystem::path& p)
{
#ifdef _WIN32
    return wide_to_utf8(p.wstring());
#else
    return p.string();
#endif
}

inline std::string env_u8(const char* name)
{
#ifdef _WIN32
    std::wstring wn = utf8_to_wide(name);
    DWORD n = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (n == 0) return "";
    std::wstring buf(n, L'\0');
    DWORD got = GetEnvironmentVariableW(wn.c_str(), buf.data(), n);
    if (got == 0) return "";
    buf.resize(got);
    return wide_to_utf8(buf);
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
#endif
}

// Keep the setup executable independently linkable (no emulator/config runtime).
bool setup_writable_probe(const std::string& dir)
{
    static std::atomic<unsigned long> seq{0};
    const auto root = u8_path(dir);
#ifdef _WIN32
    DWORD attr = GetFileAttributesW(root.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    auto probe = root / (".overedv-probe-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(seq++));
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    bool ok = WriteFile(h, "1", 1, &count, nullptr) && count == 1;
    CloseHandle(h);
    return ok;
#else
    int d = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0) return false;
    auto name = ".overedv-probe-" + std::to_string(getpid()) + "-" + std::to_string(seq++);
    int fd = openat(d, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = fd >= 0;
    if (ok) {
        ok = write(fd, "1", 1) == 1;
        if (close(fd)) ok = false;
        if (unlinkat(d, name.c_str(), 0)) ok = false;
    }
    close(d);
    return ok;
#endif
}
void setup_export(const char* key, const std::string& value)
{
#ifdef _WIN32
    SetEnvironmentVariableW(utf8_to_wide(key).c_str(), utf8_to_wide(value).c_str());
#else
    setenv(key, value.c_str(), 1);
#endif
}

/* Cross-platform interprocess lock for portable Python bootstrap */
struct BootstrapLock {
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    bool acquire(const std::filesystem::path& lock_path, const std::atomic<bool>& cancel)
    {
        for (int attempt = 0; attempt < 600 && !cancel.load(); ++attempt) {
            h = CreateFileW(lock_path.wstring().c_str(), GENERIC_READ | GENERIC_WRITE,
                            0 /* exclusive */, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) return true;
            const DWORD err = GetLastError();
            if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) {
                return false; /* Permanent error (e.g. read-only Program Files); do not stall 60s. */
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }
    ~BootstrapLock()
    {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
#else
    int fd = -1;
    bool acquire(const std::filesystem::path& lock_path, const std::atomic<bool>& cancel)
    {
        fd = open(lock_path.c_str(), O_CREAT | O_RDWR, 0600);
        if (fd < 0) return false;
        for (int attempt = 0; attempt < 600 && !cancel.load(); ++attempt) {
            if (flock(fd, LOCK_EX | LOCK_NB) == 0) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        close(fd);
        fd = -1;
        return false;
    }
    ~BootstrapLock()
    {
        if (fd >= 0) {
            flock(fd, LOCK_UN);
            close(fd);
        }
    }
#endif
};

#ifndef _WIN32
/* Restore host LD_LIBRARY_PATH before execing external host tools (kdialog, zenity, curl, tar, python3)
 * so AppImage-bundled libraries in $APPDIR/usr/lib never break host binaries on SteamOS/Arch/Fedora. */
static void restore_host_ld_library_path()
{
    const char* has_orig = std::getenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
    if (!has_orig) return;
    const char* orig = std::getenv("OVEREDV_ORIG_LD_LIBRARY_PATH");
    if (std::strcmp(has_orig, "1") == 0 && orig && *orig) {
        setenv("LD_LIBRARY_PATH", orig, 1);
    } else {
        unsetenv("LD_LIBRARY_PATH");
    }
}
#endif

/* Native OS folder/file dialog (no shell interpolation!) */
struct OsPickResult {
    bool        backend_available = true;
    std::string path;
};

OsPickResult pick_os_path(SDL_Window* owner_win, bool pick_file, const std::string& title,
                          const std::string& filter_kdialog = "",
                          const std::string& filter_zenity = "",
                          const wchar_t* filter_win = nullptr)
{
#ifdef _WIN32
    (void)filter_kdialog;
    (void)filter_zenity;
    HWND hwnd_owner = nullptr;
    if (owner_win) {
        SDL_SysWMinfo wm{};
        SDL_VERSION(&wm.version);
        if (SDL_GetWindowWMInfo(owner_win, &wm)) {
            hwnd_owner = wm.info.win.window;
        }
    }
    std::wstring wtitle = utf8_to_wide(title);
    if (pick_file) {
        std::vector<wchar_t> buf(32768, L'\0');
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd_owner;
        ofn.lpstrFile = buf.data();
        ofn.nMaxFile = static_cast<DWORD>(buf.size());
        ofn.lpstrTitle = wtitle.c_str();
        if (filter_win && *filter_win) {
            ofn.lpstrFilter = filter_win;
            ofn.nFilterIndex = 1;
        }
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) return {true, wide_to_utf8(buf.data())};
        return {true, ""};
    } else {
        HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::string out;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dlg))) && dlg) {
            DWORD opts = 0;
            if (SUCCEEDED(dlg->GetOptions(&opts))) {
                dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            }
            dlg->SetTitle(wtitle.c_str());
            if (SUCCEEDED(dlg->Show(hwnd_owner))) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                    PWSTR wpath = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                        out = wide_to_utf8(wpath);
                        CoTaskMemFree(wpath);
                    }
                    item->Release();
                }
            }
            dlg->Release();
        } else {
            BROWSEINFOW bi{};
            bi.hwndOwner = hwnd_owner;
            bi.lpszTitle = wtitle.c_str();
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
            if (pidl) {
                wchar_t buf[32768] = {};
                if (SHGetPathFromIDListW(pidl, buf) != FALSE) out = wide_to_utf8(buf);
                CoTaskMemFree(pidl);
            }
        }
        if (SUCCEEDED(hr_co)) CoUninitialize();
        return {true, out};
    }
#else
    (void)owner_win;
    (void)filter_win;
    struct DialogResult {
        bool launched = false;
        std::string path;
    };
    auto run_dialog = [](const std::vector<std::string>& argv) -> DialogResult {
        std::vector<char*> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
        cargv.push_back(nullptr);

        int pipefd[2];
        if (pipe(pipefd) != 0) return {false, ""};
        pid_t pid = fork();
        if (pid == 0) {
            restore_host_ld_library_path();
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
            close(pipefd[1]);
            execvp(cargv[0], cargv.data());
            _exit(127);
        }
        close(pipefd[1]);
        if (pid < 0) {
            close(pipefd[0]);
            return {false, ""};
        }
        std::string out;
        char buf[512];
        ssize_t n;
        while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
            out.append(buf, static_cast<size_t>(n));
        }
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        /* Signal crash (e.g. kdialog missing Qt plugin on GNOME) or 126/127 -> allow fallback. */
        if (WIFSIGNALED(st)) return {false, ""};
        const int code = WIFEXITED(st) ? WEXITSTATUS(st) : 127;
        if (code == 126 || code == 127) return {false, ""};
        if (code != 0) return {true, ""};
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        return {true, out};
    };

    const char* home_env = std::getenv("HOME");
    const std::string start_dir = (home_env && *home_env) ? std::string(home_env) : ".";
    const char* de_env = std::getenv("XDG_CURRENT_DESKTOP");
    std::string de = de_env ? std::string(de_env) : "";
    for (char& ch : de) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    const bool prefer_kde = (de.find("kde") != std::string::npos || de.find("plasma") != std::string::npos);

    auto try_kdialog = [&]() -> DialogResult {
        if (pick_file) {
            std::vector<std::string> kd = {"kdialog", "--title", title, "--getopenfilename", start_dir};
            if (!filter_kdialog.empty()) kd.push_back(filter_kdialog);
            return run_dialog(kd);
        }
        return run_dialog({"kdialog", "--title", title, "--getexistingdirectory", start_dir});
    };
    auto try_zenity_like = [&](const char* bin) -> DialogResult {
        if (pick_file) {
            std::vector<std::string> zn = {bin, "--file-selection", "--title=" + title,
                                           "--filename=" + start_dir + "/"};
            if (!filter_zenity.empty()) {
                zn.push_back("--file-filter=" + filter_zenity);
                zn.push_back("--file-filter=All files | *");
            }
            return run_dialog(zn);
        }
        return run_dialog({bin, "--file-selection", "--directory", "--title=" + title,
                           "--filename=" + start_dir + "/"});
    };

    DialogResult r{};
    if (prefer_kde) {
        r = try_kdialog();
        if (!r.launched) r = try_zenity_like("zenity");
    } else {
        r = try_zenity_like("zenity");
        if (!r.launched) r = try_kdialog();
    }
    if (!r.launched) r = try_zenity_like("yad");
    if (!r.launched) r = try_zenity_like("qarma");
    return {r.launched, r.path};
#endif
}

/* Open a file in the host desktop viewer without inheriting AppImage LD_LIBRARY_PATH
 * or leaving unreaped zombie child processes on Linux. */
void open_file_in_os(const std::string& path)
{
    if (path.empty()) return;
#ifdef _WIN32
    std::wstring wp = utf8_to_wide(path);
    ShellExecuteW(nullptr, L"open", wp.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        pid_t grand = fork();
        if (grand == 0) {
            restore_host_ld_library_path();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
            const char* argv[] = {"xdg-open", path.c_str(), nullptr};
            execvp("xdg-open", const_cast<char* const*>(argv));
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) {
        int st = 0;
        waitpid(pid, &st, 0);
    }
#endif
}

struct ScanState {
    bool loaded = false;
    bool disc_ok = false;
    std::string disc_kind;
    std::string disc_path;
    std::string disc_msg = "Scanning...";

    bool eboot_ok = false;
    std::string eboot_status;
    std::string eboot_path;
    std::string eboot_msg = "Scanning...";

    bool fw_ok = false;
    std::string fw_status;
    std::string fw_path;
    std::string fw_msg = "Scanning...";

    bool rpcs3_needed = false;
    bool rpcs3_ok = true;
    std::string rpcs3_bin;
    std::string rpcs3_msg = "Scanning...";

    bool compiler_ok = false;
    std::string compiler_msg = "Scanning...";

    std::string rpcs3_save;
    std::string dlc_rap;
    bool already_built = false;
    bool can_build = false;
};

enum class ViewMode { Configure, Building, Done, Error };

struct SetupApp {
    /* CLI options */
    std::string python_bin =
#ifdef _WIN32
        "python";
#else
        "python3";
#endif
    std::string builder_script;
    std::string src_root;
    std::string ps3recomp_dir;
    std::string data_dir;

    /* User overrides */
    std::string override_disc;
    std::string override_eboot;
    std::string override_fw;
    std::string override_rpcs3;
    bool import_save = true;

    /* Live shared state */
    std::mutex mtx;
    ViewMode mode = ViewMode::Configure;
    ScanState scan;
    int step_index = 0;
    int step_total = 7;
    std::string step_name = "Preparing Game Files";
    std::string step_detail;
    double progress_frac = 0.0;
    double eta_s = -1.0;
    std::string progress_label;
    std::deque<std::string> logs;
    std::string bootstrap_status;
    std::string error_msg;
    std::string error_detail;
    std::string error_log_path;
    int error_scroll = 0;
    int error_max_scroll = 0;
    std::chrono::steady_clock::time_point copied_until{};
    std::string done_module;
    std::atomic<bool> worker_running{false};
    std::atomic<bool> cancel_requested{false};
    bool python_explicit = false;
    bool python_ready = false;
    std::thread worker_thread;
    std::mutex proc_mtx;
#ifndef _WIN32
    pid_t child_pgid = 0;
#else
    HANDLE child_job = nullptr;
    HANDLE child_proc = nullptr;
#endif

    void join_worker()
    {
        if (worker_thread.joinable()) {
            worker_thread.join();
        }
    }

    void shutdown()
    {
        kill_child();
        join_worker();
    }

    ~SetupApp()
    {
        shutdown();
    }

    void push_log_locked(const std::string& line)
    {
        if (line.empty()) return;
        logs.push_back(line);
        while (logs.size() > 200) logs.pop_front();
    }

    void kill_child()
    {
        std::lock_guard<std::mutex> plk(proc_mtx);
        cancel_requested.store(true);
#ifndef _WIN32
        if (child_pgid > 0) {
            kill(-child_pgid, SIGTERM);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            kill(-child_pgid, SIGKILL);
        }
#else
        if (child_job) {
            TerminateJobObject(child_job, 1);
        } else if (child_proc) {
            TerminateProcess(child_proc, 1);
        }
#endif
    }

    std::vector<std::string> base_builder_argv(const char* mode_flag)
    {
        std::vector<std::string> argv = {
            python_bin, "-E", "-B", "-X", "utf8", builder_script, mode_flag, "--json",
            "--data-dir", data_dir,
            "--src-root", src_root,
        };
        if (!ps3recomp_dir.empty()) {
            argv.push_back("--ps3recomp");
            argv.push_back(ps3recomp_dir);
        }
        std::string ov_disc, ov_eboot, ov_fw, ov_rpcs3;
        bool want_import_save = false;
        {
            std::lock_guard<std::mutex> lk(mtx);
            ov_disc = override_disc;
            ov_eboot = override_eboot;
            ov_fw = override_fw;
            ov_rpcs3 = override_rpcs3;
            want_import_save = import_save;
        }
        if (!ov_disc.empty()) {
            argv.push_back("--vfs-root");
            argv.push_back(ov_disc);
        }
        if (!ov_eboot.empty()) {
            argv.push_back("--eboot");
            argv.push_back(ov_eboot);
        }
        if (!ov_fw.empty()) {
            argv.push_back("--firmware");
            argv.push_back(ov_fw);
        }
        if (!ov_rpcs3.empty()) {
            argv.push_back("--rpcs3");
            argv.push_back(ov_rpcs3);
        }
        if (std::strcmp(mode_flag, "--build") == 0 && want_import_save) {
            argv.push_back("--import-save");
        }
        return argv;
    }

    void handle_json_line(const std::string& line)
    {
        if (line.empty() || line[0] != '{') {
            std::lock_guard<std::mutex> lk(mtx);
            push_log_locked(line);
            return;
        }
        const std::string kind = json_get_string(line, "type");
        std::lock_guard<std::mutex> lk(mtx);
        if (kind == "scan") {
            ScanState s;
            s.loaded = true;
            const std::string d = json_get_object(line, "disc");
            s.disc_ok = json_get_bool(d, "ok");
            s.disc_kind = json_get_string(d, "kind");
            s.disc_path = json_get_string(d, "path");
            s.disc_msg = json_get_string(d, "message");

            const std::string eb = json_get_object(line, "eboot");
            s.eboot_ok = json_get_bool(eb, "ok");
            s.eboot_status = json_get_string(eb, "status");
            s.eboot_path = json_get_string(eb, "elf_path");
            if (s.eboot_path.empty()) s.eboot_path = json_get_string(eb, "bin_path");
            s.eboot_msg = json_get_string(eb, "message");

            const std::string fw = json_get_object(line, "firmware");
            s.fw_ok = json_get_bool(fw, "ok");
            s.fw_status = json_get_string(fw, "status");
            s.fw_path = json_get_string(fw, "dev_flash");
            s.fw_msg = json_get_string(fw, "message");

            const std::string rp = json_get_object(line, "rpcs3");
            s.rpcs3_needed = json_get_bool(rp, "needed");
            s.rpcs3_ok = json_get_bool(rp, "ok");
            s.rpcs3_bin = json_get_string(rp, "binary");
            s.rpcs3_msg = json_get_string(rp, "message");

            const std::string cp = json_get_object(line, "compiler");
            s.compiler_ok = json_get_bool(cp, "ok");
            s.compiler_msg = json_get_string(cp, "message");

            const std::string ex = json_get_object(line, "extras");
            s.rpcs3_save = json_get_string(ex, "rpcs3_save");
            s.dlc_rap = json_get_string(ex, "dlc_rap");

            s.already_built = json_get_bool(line, "already_built");
            s.can_build = json_get_bool(line, "can_build");
            scan = std::move(s);
        } else if (kind == "step") {
            step_index = static_cast<int>(json_get_number(line, "index", 0));
            step_total = std::max(1, static_cast<int>(json_get_number(line, "total", 7)));
            step_name = json_get_string(line, "name");
            step_detail = json_get_string(line, "detail");
            progress_frac = 0.0;
            eta_s = -1.0;
            progress_label.clear();
            push_log_locked("==> " + step_name + ": " + step_detail);
        } else if (kind == "progress") {
            progress_frac = std::clamp(json_get_number(line, "fraction", 0.0), 0.0, 1.0);
            eta_s = json_get_number(line, "eta_s", -1.0);
            progress_label = json_get_string(line, "label");
        } else if (kind == "log") {
            push_log_locked(json_get_string(line, "line"));
        } else if (kind == "done") {
            done_module = json_get_string(line, "game_module");
            progress_frac = 1.0;
            mode = ViewMode::Done;
        } else if (kind == "error") {
            error_msg = json_get_string(line, "message", "Setup failed");
            error_detail = json_get_string(line, "detail");
            std::string lp = json_get_string(line, "log_path");
            if (!lp.empty()) error_log_path = lp;
            if (!error_msg.empty()) push_log_locked("ERROR: " + error_msg);
            if (!error_detail.empty()) {
                size_t p = 0;
                while (p < error_detail.size()) {
                    size_t nl = error_detail.find('\n', p);
                    std::string seg = (nl == std::string::npos) ? error_detail.substr(p) : error_detail.substr(p, nl - p);
                    if (!seg.empty()) push_log_locked("  " + seg);
                    if (nl == std::string::npos) break;
                    p = nl + 1;
                }
            }
            error_scroll = 1000000; /* auto-scroll to latest error lines */
            if (!cancel_requested.load()) {
                mode = ViewMode::Error;
            }
        }
    }

    int run_builder_sync(const std::vector<std::string>& argv)
    {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) return 1;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

        std::wstring cmdline;
        for (size_t i = 0; i < argv.size(); ++i) {
            if (i) cmdline.push_back(L' ');
            cmdline += quote_win_arg_w(utf8_to_wide(argv[i]));
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.hStdOutput = wr;
        si.hStdError = wr;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
        mutable_cmd.push_back(L'\0');

        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }

        BOOL ok = FALSE;
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                CloseHandle(wr);
                CloseHandle(rd);
                if (job) CloseHandle(job);
                return 1;
            }
            ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                                CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
            if (ok) {
                if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
                    CloseHandle(job);
                    job = nullptr;
                }
                child_job = job;
                child_proc = pi.hProcess;
                ResumeThread(pi.hThread);
            }
        }
        CloseHandle(wr);
        if (!ok) {
            CloseHandle(rd);
            if (job) CloseHandle(job);
            return 1;
        }
        std::string buf_line;
        char tmp[1024];
        DWORD nread = 0;
        while (ReadFile(rd, tmp, sizeof(tmp), &nread, nullptr) && nread > 0) {
            for (DWORD i = 0; i < nread; ++i) {
                if (tmp[i] == '\n') {
                    if (!buf_line.empty() && buf_line.back() == '\r') buf_line.pop_back();
                    handle_json_line(buf_line);
                    buf_line.clear();
                } else {
                    buf_line.push_back(tmp[i]);
                }
            }
        }
        if (!buf_line.empty()) handle_json_line(buf_line);
        CloseHandle(rd);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD ec = 1;
        GetExitCodeProcess(pi.hProcess, &ec);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_proc = nullptr;
            child_job = nullptr;
        }
        if (job) CloseHandle(job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return static_cast<int>(ec);
#else
        std::vector<char*> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
        cargv.push_back(nullptr);

        int pipefd[2];
        if (pipe(pipefd) != 0) return 1;
        pid_t pid = -1;
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                close(pipefd[0]);
                close(pipefd[1]);
                return 1;
            }
            pid = fork();
            if (pid == 0) {
                setpgid(0, 0);
                restore_host_ld_library_path();
                close(pipefd[0]);
                dup2(pipefd[1], STDOUT_FILENO);
                dup2(pipefd[1], STDERR_FILENO);
                close(pipefd[1]);
                execvp(cargv[0], cargv.data());
                _exit(127);
            }
            if (pid > 0) {
                setpgid(pid, pid);
                child_pgid = pid;
            }
        }
        close(pipefd[1]);
        if (pid < 0) {
            close(pipefd[0]);
            return 1;
        }
        std::string buf_line;
        char tmp[1024];
        ssize_t nread = 0;
        while ((nread = read(pipefd[0], tmp, sizeof(tmp))) > 0) {
            for (ssize_t i = 0; i < nread; ++i) {
                if (tmp[i] == '\n') {
                    if (!buf_line.empty() && buf_line.back() == '\r') buf_line.pop_back();
                    handle_json_line(buf_line);
                    buf_line.clear();
                } else {
                    buf_line.push_back(tmp[i]);
                }
            }
        }
        if (!buf_line.empty()) handle_json_line(buf_line);
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_pgid = 0;
        }
        return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
#endif
    }

    /* Clean-room FIPS 180-4 SHA-256 for verifying portable Python downloads natively */
    static bool sha256_file_info(const std::filesystem::path& p, uint64_t& out_size, std::string& out_hex)
    {
        static const uint32_t K[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        auto rotr = [](uint32_t x, uint32_t n) -> uint32_t { return (x >> n) | (x << (32u - n)); };
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        uint32_t st[8] = {
            0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
            0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
        };
        uint8_t blk[64];
        size_t blen = 0;
        uint64_t total = 0;
        auto process = [&](const uint8_t* b) {
            uint32_t w[64];
            for (int i = 0; i < 16; ++i) {
                w[i] = (static_cast<uint32_t>(b[i * 4]) << 24) |
                       (static_cast<uint32_t>(b[i * 4 + 1]) << 16) |
                       (static_cast<uint32_t>(b[i * 4 + 2]) << 8) |
                        static_cast<uint32_t>(b[i * 4 + 3]);
            }
            for (int i = 16; i < 64; ++i) {
                uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            uint32_t a = st[0], b0 = st[1], c = st[2], d = st[3], e = st[4], f0 = st[5], g = st[6], h = st[7];
            for (int i = 0; i < 64; ++i) {
                uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                uint32_t ch = (e & f0) ^ ((~e) & g);
                uint32_t t1 = h + S1 + ch + K[i] + w[i];
                uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
                uint32_t t2 = S0 + maj;
                h = g; g = f0; f0 = e; e = d + t1; d = c; c = b0; b0 = a; a = t1 + t2;
            }
            st[0] += a; st[1] += b0; st[2] += c; st[3] += d;
            st[4] += e; st[5] += f0; st[6] += g; st[7] += h;
        };
        std::vector<uint8_t> buf(65536);
        while (f) {
            f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            size_t n = static_cast<size_t>(f.gcount());
            total += n;
            size_t off = 0;
            while (off < n) {
                size_t take = std::min(64 - blen, n - off);
                std::memcpy(blk + blen, buf.data() + off, take);
                blen += take;
                off += take;
                if (blen == 64) { process(blk); blen = 0; }
            }
        }
        uint64_t bits = total * 8ull;
        blk[blen++] = 0x80u;
        if (blen > 56) {
            std::memset(blk + blen, 0, 64 - blen);
            process(blk);
            blen = 0;
        }
        std::memset(blk + blen, 0, 56 - blen);
        for (int i = 0; i < 8; ++i) blk[56 + i] = static_cast<uint8_t>((bits >> (56 - i * 8)) & 0xFFu);
        process(blk);
        char hex[65];
        for (int i = 0; i < 8; ++i) std::snprintf(hex + i * 8, 9, "%08x", st[i]);
        hex[64] = '\0';
        out_size = total;
        out_hex = hex;
        return true;
    }

    int run_tool_quiet(const std::vector<std::string>& argv, int timeout_ms = 60000,
                       const std::filesystem::path* work_dir = nullptr)
    {
        if (cancel_requested.load()) return 130;
#ifdef _WIN32
        std::wstring cmdline;
        for (size_t i = 0; i < argv.size(); ++i) {
            if (i) cmdline.push_back(L' ');
            cmdline += quote_win_arg_w(utf8_to_wide(argv[i]));
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> mcmd(cmdline.begin(), cmdline.end());
        mcmd.push_back(L'\0');
        std::wstring wcwd = work_dir ? work_dir->wstring() : L"";
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }
        BOOL ok = CreateProcessW(nullptr, mcmd.data(), nullptr, nullptr, FALSE,
                                 CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                                 wcwd.empty() ? nullptr : wcwd.c_str(), &si, &pi);
        if (!ok) {
            if (job) CloseHandle(job);
            return 127;
        }
        if (job) AssignProcessToJobObject(job, pi.hProcess);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                TerminateProcess(pi.hProcess, 1);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                if (job) CloseHandle(job);
                return 130;
            }
            child_proc = pi.hProcess;
            child_job = job;
        }
        ResumeThread(pi.hThread);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        bool timed_out = false;
        while (WaitForSingleObject(pi.hProcess, 50) == WAIT_TIMEOUT) {
            if (cancel_requested.load() || std::chrono::steady_clock::now() >= deadline) {
                timed_out = true;
                if (job) TerminateJobObject(job, 1);
                else TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 1000);
                break;
            }
        }
        DWORD ec = 1;
        GetExitCodeProcess(pi.hProcess, &ec);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_proc = nullptr;
            child_job = nullptr;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (job) CloseHandle(job);
        return timed_out ? 124 : static_cast<int>(ec);
#else
        std::vector<char*> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
        cargv.push_back(nullptr);
        std::string cwd_s = work_dir ? work_dir->string() : "";

        pid_t pid = fork();
        if (pid == 0) {
            setpgid(0, 0);
            restore_host_ld_library_path();
            if (!cwd_s.empty()) {
                if (chdir(cwd_s.c_str()) != 0) _exit(126);
            }
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
            execvp(cargv[0], cargv.data());
            _exit(127);
        }
        if (pid < 0) return 127;
        setpgid(pid, pid);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                kill(-pid, SIGKILL);
                waitpid(pid, nullptr, 0);
                return 130;
            }
            child_pgid = pid;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        int st = 0;
        bool timed_out = false;
        while (true) {
            pid_t r = waitpid(pid, &st, WNOHANG);
            if (r == pid) break;
            if (r < 0) { st = 1; break; }
            if (cancel_requested.load() || std::chrono::steady_clock::now() >= deadline) {
                timed_out = true;
                kill(-pid, SIGTERM);
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                kill(-pid, SIGKILL);
                waitpid(pid, &st, 0);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_pgid = -1;
        }
        if (timed_out) return 124;
        return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
#endif
    }

    bool probe_python(const std::string& bin)
    {
        if (cancel_requested.load()) return false;
        return run_tool_quiet(
            {bin, "-E", "-c", "import sys; raise SystemExit(0 if sys.version_info >= (3, 10) else 1)"},
            15000) == 0;
    }

    /* Ensures a working Python >= 3.10 is available: checks portable cache, system PATH,
     * and if neither exists automatically downloads the pinned official portable Python
     * under an interprocess lock inside a private unique temp directory. */
    bool ensure_python()
    {
        if (cancel_requested.load()) return false;
        if (python_ready && probe_python(python_bin)) return true;

        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path tools_dir = u8_path(data_dir) / "tools";
        const fs::path py_dir = tools_dir / "python";
#ifdef _WIN32
        const fs::path cached_py = py_dir / "python.exe";
        const char* tool_key = "python-win64";
        const char* def_url  = "https://www.python.org/ftp/python/3.13.9/python-3.13.9-embed-amd64.zip";
        const uint64_t def_sz = 10926675ull;
        const char* def_sha  = "91d828c2da3a029b41699e918674a0cb379c02cf20dab9c501306885f837402a";
#else
        const fs::path cached_py = py_dir / "bin" / "python3";
        const char* tool_key = "python-linux-x64";
        const char* def_url  = "https://github.com/astral-sh/python-build-standalone/releases/download/20261021/cpython-3.13.17%2B20261021-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz";
        const uint64_t def_sz = 35356674ull;
        const char* def_sha  = "f829adc9d888e76c8801b4799ed444188d35239fcae3a9808a99ec5cb0d8d92c";
#endif

        if (python_explicit && probe_python(python_bin)) {
            python_ready = true;
            return true;
        }
        if (fs::is_regular_file(cached_py, ec) && probe_python(path_u8(cached_py))) {
            python_bin = path_u8(cached_py);
            python_ready = true;
            return true;
        }
        if (!python_explicit && probe_python(python_bin)) {
            python_ready = true;
            return true;
        }
        if (cancel_requested.load()) return false;

        fs::create_directories(tools_dir, ec);
        BootstrapLock lock;
        if (!lock.acquire(tools_dir / ".python_bootstrap.lock", cancel_requested)) {
            return false;
        }
        /* Re-check after acquiring lock in case a sibling instance just finished installing */
        if (fs::is_regular_file(cached_py, ec) && probe_python(path_u8(cached_py))) {
            python_bin = path_u8(cached_py);
            python_ready = true;
            return true;
        }
        if (cancel_requested.load()) return false;

        /* Read pinned Python URL/size/SHA-256 from scripts/toolchain.json if present */
        std::string url = def_url;
        uint64_t exp_sz = def_sz;
        std::string exp_sha = def_sha;
        {
            std::ifstream tf(u8_path(src_root) / "scripts" / "toolchain.json");
            if (tf) {
                std::string text((std::istreambuf_iterator<char>(tf)), std::istreambuf_iterator<char>());
                std::string tools_obj = json_get_object(text, "tools");
                std::string entry = json_get_object(tools_obj, tool_key);
                std::string u = json_get_string(entry, "url");
                std::string sh = json_get_string(entry, "sha256");
                double sz = json_get_number(entry, "size", 0.0);
                if (!u.empty() && !sh.empty() && sz > 0.0) {
                    url = u;
                    exp_sha = sh;
                    exp_sz = static_cast<uint64_t>(sz);
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(mtx);
            bootstrap_status = "Downloading portable Python (one-time)...";
        }
        /* Private unique staging directory inside tools/ (prevents races and TOCTOU) */
        const uint64_t nonce = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
        const uint64_t my_pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
        const uint64_t my_pid = static_cast<uint64_t>(getpid());
#endif
        const fs::path stage_dir = tools_dir / (".py_stage_" + std::to_string(my_pid) + "_" + std::to_string(nonce));
        fs::create_directories(stage_dir, ec);
        if (ec) return false;
#ifndef _WIN32
        chmod(stage_dir.c_str(), 0700);
#endif
        auto cleanup_stage = [&]() {
            std::error_code cec;
            fs::remove_all(stage_dir, cec);
        };

#ifdef _WIN32
        auto win_sys32_tool = [&](const char* exe_name) -> std::string {
            std::string sr = env_u8("SystemRoot");
            if (sr.empty()) sr = "C:\\Windows";
            fs::path p = fs::path(utf8_to_wide(sr)) / "System32" / exe_name;
            std::error_code tec;
            if (fs::is_regular_file(p, tec)) return path_u8(p);
            return exe_name;
        };
        const std::string sys_curl = win_sys32_tool("curl.exe");
        const std::string sys_tar  = win_sys32_tool("tar.exe");
        const fs::path dl_path = stage_dir / "python.zip";
        int rc = run_tool_quiet(
            {sys_curl, "-fSL", "--retry", "3", "--connect-timeout", "30", "--max-time", "240",
             "-o", "python.zip", url},
            260000, &stage_dir);
#else
        const fs::path dl_path = stage_dir / "python.tar.gz";
        int rc = run_tool_quiet(
            {"curl", "-fSL", "--retry", "3", "--connect-timeout", "30", "--max-time", "240",
             "-o", "python.tar.gz", url},
            260000, &stage_dir);
        if (rc == 127 && !cancel_requested.load()) {
            rc = run_tool_quiet(
                {"wget", "-q", "--timeout=30", "--tries=3", "-O", "python.tar.gz", url},
                260000, &stage_dir);
        }
#endif
        if (rc != 0 || cancel_requested.load()) {
            cleanup_stage();
            return false;
        }

        {
            std::lock_guard<std::mutex> lk(mtx);
            bootstrap_status = "Verifying & unpacking portable Python...";
        }
        uint64_t got_sz = 0;
        std::string got_sha;
        if (!sha256_file_info(dl_path, got_sz, got_sha) || got_sz != exp_sz || got_sha != exp_sha) {
            cleanup_stage();
            return false;
        }
        if (cancel_requested.load()) {
            cleanup_stage();
            return false;
        }

        const fs::path unpack_tmp = stage_dir / "unpacked";
        fs::create_directories(unpack_tmp, ec);
#ifdef _WIN32
        rc = run_tool_quiet({sys_tar, "-xf", "python.zip", "-C", "unpacked"}, 120000, &stage_dir);
        /* Remove embeddable ._pth so standard sys.path works for script subdirectories */
        if (rc == 0) {
            for (const auto& ent : fs::directory_iterator(unpack_tmp, ec)) {
                if (ent.path().extension() == L"._pth") fs::remove(ent.path(), ec);
            }
        }
        const fs::path staged_py = unpack_tmp / "python.exe";
#else
        rc = run_tool_quiet(
            {"tar", "-xzf", "python.tar.gz", "-C", "unpacked", "--strip-components=1"},
            120000, &stage_dir);
        const fs::path staged_py = unpack_tmp / "bin" / "python3";
#endif
        fs::remove(dl_path, ec);
        if (rc != 0 || cancel_requested.load() || !fs::is_regular_file(staged_py, ec) ||
            !probe_python(path_u8(staged_py))) {
            cleanup_stage();
            return false;
        }

        /* Protected swap with rollback and Windows Defender retry backoff */
        auto retry_rename = [](const fs::path& a, const fs::path& b, std::error_code& out_ec) {
            out_ec.clear();
            for (int r = 0; r < 12; ++r) {
                fs::rename(a, b, out_ec);
                if (!out_ec) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(50 * (r + 1)));
            }
        };
        const fs::path backup_dir = stage_dir / "prev_python";
        bool moved_old = false;
        if (fs::exists(py_dir, ec)) {
            retry_rename(py_dir, backup_dir, ec);
            if (ec) {
                cleanup_stage();
                return false;
            }
            moved_old = true;
        }
        retry_rename(unpack_tmp, py_dir, ec);
        if (ec) {
            if (moved_old) {
                std::error_code rbec;
                retry_rename(backup_dir, py_dir, rbec);
            }
            cleanup_stage();
            return false;
        }
        cleanup_stage();
        if (fs::is_regular_file(cached_py, ec) && probe_python(path_u8(cached_py))) {
            python_bin = path_u8(cached_py);
            python_ready = true;
            std::lock_guard<std::mutex> lk(mtx);
            bootstrap_status.clear();
            return true;
        }
        return false;
    }

    void start_scan()
    {
        if (worker_running.exchange(true)) return;
        join_worker();
        {
            std::lock_guard<std::mutex> lk(mtx);
            scan.loaded = false;
        }
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            cancel_requested.store(false);
        }
        worker_thread = std::thread([this]() {
            if (!ensure_python()) {
                if (!cancel_requested.load()) {
                    std::lock_guard<std::mutex> lk(mtx);
                    bootstrap_status = "Portable Python download failed - check internet connection or install Python 3, then click Re-Scan.";
                    scan.loaded = true;
                    scan.disc_ok = false;
                    scan.eboot_ok = false;
                    scan.fw_ok = false;
                    scan.rpcs3_ok = false;
                    scan.rpcs3_needed = false;
                    scan.compiler_ok = false;
                    scan.can_build = false;
                    scan.disc_msg = "Scan unavailable until Python 3 is ready.";
                    scan.eboot_msg = "Scan unavailable until Python 3 is ready.";
                    scan.fw_msg = "Scan unavailable until Python 3 is ready.";
                    scan.rpcs3_msg = "Scan unavailable until Python 3 is ready.";
                    scan.compiler_msg = "Python 3 unavailable - install Python 3 or check internet connection.";
                }
                worker_running.store(false);
                return;
            }
            if (cancel_requested.load()) {
                worker_running.store(false);
                return;
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                bootstrap_status.clear();
            }
            auto argv = base_builder_argv("--scan");
            int rc = run_builder_sync(argv);
            if (rc != 0) {
                std::lock_guard<std::mutex> lk(mtx);
                if (!scan.loaded) {
                    bootstrap_status = "Auto-scan failed (builder exit " + std::to_string(rc) + ") - verify Python / permissions and click Re-Scan.";
                    scan.loaded = true;
                    scan.disc_ok = false;
                    scan.eboot_ok = false;
                    scan.fw_ok = false;
                    scan.rpcs3_ok = false;
                    scan.rpcs3_needed = false;
                    scan.compiler_ok = false;
                    scan.can_build = false;
                    scan.disc_msg = "Auto-scan did not complete - browse manually or click Re-Scan.";
                    scan.eboot_msg = "Auto-scan did not complete - click Re-Scan to retry.";
                    scan.fw_msg = "Auto-scan did not complete - browse dev_flash/ or click Re-Scan.";
                    scan.rpcs3_msg = "Auto-scan did not complete.";
                    scan.compiler_msg = "Build-tool check failed - click Re-Scan to retry.";
                }
            }
            worker_running.store(false);
        });
    }

    void start_build()
    {
        if (worker_running.exchange(true)) return;
        join_worker();
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            cancel_requested.store(false);
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            mode = ViewMode::Building;
            step_index = 0;
            step_total = 7;
            step_name = "Preparing Game Files";
            step_detail = "Starting automated OveredV build...";
            progress_frac = 0.0;
            eta_s = -1.0;
            progress_label.clear();
            logs.clear();
            error_msg.clear();
            error_detail.clear();
            error_log_path = path_u8(u8_path(data_dir) / "setup" / "build.log");
            error_scroll = 0;
            error_max_scroll = 0;
        }
        auto argv = base_builder_argv("--build");
        worker_thread = std::thread([this, argv]() {
            int rc = run_builder_sync(argv);
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (cancel_requested.load()) {
                    mode = ViewMode::Configure;
                } else if (rc != 0 && mode != ViewMode::Error) {
                    mode = ViewMode::Error;
                    error_scroll = 1000000;
                    if (error_msg.empty()) error_msg = "Build stopped with exit code " + std::to_string(rc);
                }
            }
            worker_running.store(false);
        });
    }

    std::string build_clipboard_error_text()
    {
        std::lock_guard<std::mutex> lk(mtx);
        std::string out = "OveredV Setup Error\n";
        out += "Step: " + step_name + "\n";
        if (!error_msg.empty()) out += "Error: " + error_msg + "\n";
        if (!error_detail.empty()) out += error_detail + "\n";
        if (!error_log_path.empty()) out += "Log file: " + error_log_path + "\n";
        out += "\n--- Recent Build Log ---\n";
        int start = std::max(0, static_cast<int>(logs.size()) - 40);
        for (int i = start; i < static_cast<int>(logs.size()); ++i) {
            out += logs[static_cast<size_t>(i)] + "\n";
        }
        return out;
    }
};

struct HitBox {
    int x, y, w, h;
    int action;
};

enum ActionId {
    ACT_NONE = 0,
    ACT_BROWSE_DISC,
    ACT_BROWSE_DISC_ISO,
    ACT_BROWSE_EBOOT,
    ACT_BROWSE_FW,
    ACT_BROWSE_RPCS3,
    ACT_TOGGLE_IMPORT_SAVE,
    ACT_RESCAN,
    ACT_RESET_OVERRIDES,
    ACT_START_BUILD,
    ACT_LAUNCH,
    ACT_CANCEL_BUILD,
    ACT_BACK_TO_SETUP,
    ACT_COPY_ERROR,
    ACT_OPEN_LOG,
    ACT_SCROLL_UP,
    ACT_SCROLL_DOWN,
    ACT_QUIT,
};

void draw_section_header(SDL_Renderer* r, const SdfFont& font, int x, int y, int w, int h,
                         const char* title, uint32_t accent, float text_scale = 0.88f)
{
    const int mid = std::max(2, h * 48 / 100);
    fill_grad_v(r, x, y, w, mid, 0x2F3946EEu, 0x182029EEu);
    fill_grad_v(r, x, y + mid, w, h - mid, 0x0B1016EEu, 0x151D26EEu);
    fill_rect(r, x + 1, y + 1, w - 2, 1, 0x8BA6BE44u);
    draw_border(r, x, y, w, h, 0x3D5266DDu);
    fill_rect(r, x + 1, y + 1, 3, h - 2, accent);
    const float th = 16.0f * text_scale;
    font.draw(static_cast<float>(x + 12), static_cast<float>(y) + (static_cast<float>(h) - th) * 0.5f,
              text_scale, accent, title, static_cast<float>(w - 20));
}

void render_frame(SDL_Renderer* r, const SdfFont& font, SetupApp& app,
                  int mx, int my, std::vector<HitBox>& hits, int focused_idx = -1)
{
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    hits.clear();
    auto add_button = [&](int x, int y, int w, int h, const char* label, int act,
                          int style, bool enabled = true) {
        int my_idx = -1;
        if (enabled && act != ACT_NONE) {
            my_idx = static_cast<int>(hits.size());
            hits.push_back({x, y, w, h, act});
        }
        const bool pad_foc = (my_idx >= 0 && my_idx == focused_idx);
        const bool hov = enabled && (pad_foc || (mx >= x && mx < x + w && my >= y && my < y + h));
        const int mid = std::max(2, h * 48 / 100);
        uint32_t bd = 0x314558FFu;
        uint32_t tc = kColText;
        if (!enabled) {
            fill_rect(r, x, y, w, h, kColDisabled);
            bd = 0x26313EFFu;
            tc = 0x5B6D80FFu;
            draw_border(r, x, y, w, h, bd);
        } else if (style == 1) {
            /* Primary ACV burnt-amber metallic bevel button */
            if (hov) {
                fill_grad_v(r, x, y, w, mid, 0xE26A1EFFu, 0xB84E0EFFu);
                fill_grad_v(r, x, y + mid, w, h - mid, 0x9E400AFFu, 0xBA5010FFu);
                fill_rect(r, x + 1, y + 1, w - 2, 1, 0xFFE6CC78u);
                bd = 0xFFB26EFFu;
                tc = 0xFFFFFFFFu;
            } else {
                fill_grad_v(r, x, y, w, mid, 0xC85814FFu, 0x9E420CFFu);
                fill_grad_v(r, x, y + mid, w, h - mid, 0x853508FFu, 0x9C410CFFu);
                fill_rect(r, x + 1, y + 1, w - 2, 1, 0xFFDCC058u);
                bd = 0xF28430FFu;
                tc = 0xFFF8F0FFu;
            }
            draw_border(r, x, y, w, h, bd);
        } else if (style == 2) {
            /* Crimson metallic danger/cancel button */
            if (hov) {
                fill_grad_v(r, x, y, w, mid, 0x7A2C2EFFu, 0x521B1DFFu);
                fill_grad_v(r, x, y + mid, w, h - mid, 0x3A1315FFu, 0x581E20FFu);
                fill_rect(r, x + 1, y + 1, w - 2, 1, 0xFFB0AE60u);
                bd = 0xFF706BFFu;
                tc = 0xFFFFFFFFu;
            } else {
                fill_grad_v(r, x, y, w, mid, 0x5A2022FFu, 0x3A1416FFu);
                fill_grad_v(r, x, y + mid, w, h - mid, 0x280E10FFu, 0x3E1618FFu);
                fill_rect(r, x + 1, y + 1, w - 2, 1, 0xFF989844u);
                bd = kColRed;
                tc = 0xFFE0DEFFu;
            }
            draw_border(r, x, y, w, h, bd);
        } else if (hov) {
            /* ACV sapphire-cyan glossy hover bar */
            fill_grad_v(r, x, y, w, mid, 0x2B6F94FFu, 0x163E58FFu);
            fill_grad_v(r, x, y + mid, w, h - mid, 0x0C2336FFu, 0x1F577AFFu);
            fill_rect(r, x + 1, y + 1, w - 2, 1, 0xB8F8FF78u);
            draw_border(r, x, y, w, h, 0x5CE0FFFFu);
            fill_rect(r, x + 1, y + 1, 3, h - 2, kColTitleOrange);
            tc = 0xFFFFFFFFu;
        } else {
            /* Idle brushed dark gunmetal split-horizon bevel */
            fill_grad_v(r, x, y, w, mid, 0x26323EFFu, 0x151D26FFu);
            fill_grad_v(r, x, y + mid, w, h - mid, 0x0B1016FFu, 0x141C25FFu);
            fill_rect(r, x + 1, y + 1, w - 2, 1, 0x7A94AE40u);
            draw_border(r, x, y, w, h, bd);
            tc = 0xD8E6F2FFu;
        }
        if (pad_foc) {
            draw_focus_frame(r, x, y, w, h);
        }
        const float sc = (style == 1 && h >= 44) ? 1.12f : 0.90f;
        const float tw = font.measure(label, sc);
        const float tx = static_cast<float>(x) + (static_cast<float>(w) - std::min(tw, static_cast<float>(w - 16))) * 0.5f;
        const float ty = static_cast<float>(y) + (static_cast<float>(h) - 16.0f * sc) * 0.5f;
        font.draw(tx, ty, sc, tc, label, static_cast<float>(w - 16));
    };

    /* Clear full window (including letterbox margins when maximized) + ACV steel bezel + blueprint grid */
    set_col(r, kColBg);
    SDL_RenderClear(r);
    fill_rect(r, 0, 0, kWinW, kWinH, kColBg);
    fill_grad_v(r, 14, 14, kWinW - 28, kWinH - 28, kColBezelTop, kColBezelBot);
    draw_blueprint_grid(r, 16, 16, kWinW - 32, kWinH - 32, 32);
    draw_border(r, 14, 14, kWinW - 28, kWinH - 28, kColBorder);
    draw_brackets(r, 18, 18, kWinW - 36, kWinH - 36, 18, 0x62C8E4AAu);

    /* Metallic Header Strip with ACV burnt-amber "V" crest */
    draw_bevel_panel(r, 28, 26, kWinW - 56, 66, kColBorderHi);
    fill_rect(r, 29, 27, kWinW - 58, 2, kColTitleOrange);
    draw_acv_v_mark(r, 40, 36, 46, kColTitleOrange);
    font.draw(100, 36, 1.46f, kColTitleOrange, "OVEREDV");
    font.draw(204, 42, 0.94f, kColText, "// SETUP & RECOMPILER");
    font.draw(100, 66, 0.84f, kColTextDim,
              "Armored Core V (US BLUS30516 v01.03)  |  Clean-room local build - no game files bundled");
#ifndef OVEREDV_VERSION_STR
#  define OVEREDV_VERSION_STR "v0.3.10-beta"
#endif
    {
        const float vw = font.measure(OVEREDV_VERSION_STR, 0.88f);
        const int pw = static_cast<int>(std::ceil(vw)) + 20;
        const int px = kWinW - 40 - pw;
        fill_rect(r, px, 43, pw, 26, 0x070B10FFu);
        draw_border(r, px, 43, pw, 26, kColCyanDim);
        font.draw(static_cast<float>(px + 10), 49.0f, 0.88f, kColCyan, OVEREDV_VERSION_STR);
    }

    std::lock_guard<std::mutex> lk(app.mtx);
    const bool busy = app.worker_running.load();
    const bool has_overrides = !app.override_disc.empty() || !app.override_eboot.empty() ||
                               !app.override_fw.empty() || !app.override_rpcs3.empty();

    if (app.mode == ViewMode::Configure) {
        draw_section_header(r, font, 36, 102, kWinW - 72, 24,
                            "1. VERIFY YOUR COPY OF ARMORED CORE V", kColCyan, 0.88f);
        const char* sub_hint = !app.bootstrap_status.empty()
            ? app.bootstrap_status.c_str()
            : "Select or drag-and-drop your BLUS30516 folder or .dec.iso - Update 01.03 & build tools download automatically.";
        font.draw_clipped(38, 132, 0.83f, !app.bootstrap_status.empty() ? kColAmber : kColTextDim,
                          sub_hint, static_cast<float>(kWinW - 76));

        struct RowCard {
            const char* title;
            const char* expected;
            bool ok;
            bool warn;
            bool scanning;
            const char* badge;
            std::string detail;
            const char* btn;
            int act;
            const char* btn2;
            int act2;
        };
        const bool is_scanning = !app.scan.loaded;
        const char* eb_badge = "AUTO-DOWNLOAD";
        if (is_scanning) eb_badge = "SCANNING";
        else if (app.scan.eboot_status == "decrypted") eb_badge = "VERIFIED";
        else if (app.scan.eboot_status == "encrypted") eb_badge = "AUTO-DECRYPT";
        else if (app.scan.eboot_status == "pkg") eb_badge = "PKG READY";
        else if (app.scan.eboot_status == "auto_download" || app.scan.eboot_status.empty()) eb_badge = "AUTO-DOWNLOAD";
        else if (!app.scan.eboot_ok) eb_badge = "AUTO-DOWNLOAD";

        const bool eb_cyan = (app.scan.eboot_status == "encrypted" ||
                              app.scan.eboot_status == "pkg" ||
                              app.scan.eboot_status == "auto_download" ||
                              app.scan.eboot_status.empty() ||
                              !app.scan.eboot_ok);

        RowCard rows[4] = {
            {
                "ISO / Disc Install (US BLUS30516)",
                "Expected: Extracted PS3_GAME/ folder OR .dec.iso (extensible for future JP/region ISOs)",
                app.scan.disc_ok, app.scan.disc_kind == "iso", is_scanning,
                is_scanning ? "SCANNING" : (app.scan.disc_ok ? (app.scan.disc_kind == "iso" ? "ISO READY" : "READY") : "MISSING"),
                app.scan.disc_msg,
                "FOLDER", ACT_BROWSE_DISC,
                "ISO", ACT_BROWSE_DISC_ISO
            },
            {
                "Update 01.03 Install (Official PS3 Patch)",
                "Expected: Auto-downloads from Sony CDN (or browse local .pkg / EBOOT.BIN)",
                app.scan.eboot_ok, eb_cyan, is_scanning,
                eb_badge,
                app.scan.eboot_msg,
                "BROWSE FILE", ACT_BROWSE_EBOOT,
                nullptr, ACT_NONE
            },
            {
                "RPCS3 Stuff (Decryption & Optional Save Import)",
#ifdef _WIN32
                "Expected: rpcs3.exe (optional if already decrypted; auto-detects RPCS3 saves below)",
#else
                "Expected: rpcs3.AppImage or rpcs3 (optional if already decrypted; detects RPCS3 saves)",
#endif
                app.scan.rpcs3_ok, false, is_scanning,
                is_scanning ? "SCANNING"
                    : (!app.scan.rpcs3_needed ? "OPTIONAL" : (app.scan.rpcs3_ok ? "READY" : "REQUIRED")),
                app.scan.rpcs3_msg,
                "BROWSE RPCS3", ACT_BROWSE_RPCS3,
                nullptr, ACT_NONE
            },
            {
                "PS3 Firmware Install",
                "Expected: RPCS3 dev_flash/ with libsre.sprx, libspurs_jq.sprx (+ opt. flashMP3.pic)",
                app.scan.fw_ok, app.scan.fw_status == "encrypted", is_scanning,
                is_scanning ? "SCANNING"
                    : (app.scan.fw_status == "decrypted" ? "READY"
                       : (app.scan.fw_status == "encrypted" ? "AUTO-DECRYPT" : "MISSING")),
                app.scan.fw_msg,
                "BROWSE FOLDER", ACT_BROWSE_FW,
                nullptr, ACT_NONE
            },
        };

        for (int i = 0; i < 4; ++i) {
            const int ry = 156 + i * 86;
            uint32_t pill_col = rows[i].scanning
                ? kColAmber
                : (rows[i].warn ? kColCyan : (rows[i].ok ? kColGreen : kColRed));
            uint32_t card_bd = rows[i].scanning
                ? 0x5A4C2AFFu
                : (rows[i].warn ? 0x2B5768FFu : (rows[i].ok ? 0x2A5844FFu : 0x623438FFu));
            draw_bevel_panel(r, 36, ry, kWinW - 72, 76, card_bd, pill_col);

            /* Recessed status pill (132px wide so AUTO-DOWNLOAD & AUTO-DECRYPT fit unclipped) */
            fill_rect(r, 48, ry + 24, 132, 28, 0x070B10FFu);
            draw_border(r, 48, ry + 24, 132, 28, pill_col);
            const float bw = font.measure(rows[i].badge, 0.78f);
            font.draw(48.0f + (132.0f - std::min(bw, 124.0f)) * 0.5f, static_cast<float>(ry + 31),
                      0.78f, pill_col, rows[i].badge, 124.0f);

            const float text_max = static_cast<float>(kWinW - 420);
            font.draw_clipped(194, static_cast<float>(ry + 10), 0.96f, kColText, rows[i].title, text_max);
            font.draw_clipped(194, static_cast<float>(ry + 32), 0.82f, 0x84C8DCFFu, rows[i].expected, text_max);
            font.draw_clipped(194, static_cast<float>(ry + 52), 0.82f, kColTextDim, rows[i].detail, text_max);

            if (rows[i].btn2 && rows[i].act2 != ACT_NONE) {
                add_button(kWinW - 196, ry + 21, 76, 34, rows[i].btn, rows[i].act, 0, !busy);
                add_button(kWinW - 112, ry + 21, 64, 34, rows[i].btn2, rows[i].act2, 0, !busy);
            } else {
                add_button(kWinW - 196, ry + 21, 148, 34, rows[i].btn, rows[i].act, 0, !busy);
            }
        }

        /* Options & automatic toolchain bar */
        const int oy = 504;
        draw_bevel_panel(r, 36, oy, kWinW - 72, 66, kColBorder);
        if (!app.scan.rpcs3_save.empty()) {
            const int cbx = 48, cby = oy + 8, cbw = 290, cbh = 26;
            int cb_idx = -1;
            if (!busy) {
                cb_idx = static_cast<int>(hits.size());
                hits.push_back({cbx, cby, cbw, cbh, ACT_TOGGLE_IMPORT_SAVE});
            }
            const bool cb_pad = (cb_idx >= 0 && cb_idx == focused_idx);
            const bool cb_hov = !busy && (cb_pad || (mx >= cbx && mx < cbx + cbw && my >= cby && my < cby + cbh));
            if (cb_hov) {
                fill_rect(r, cbx, cby, cbw, cbh, 0x163246AAu);
                draw_border(r, cbx, cby, cbw, cbh, 0x5CE0FFFFu);
            }
            if (cb_pad) draw_focus_frame(r, cbx, cby, cbw, cbh);
            fill_rect(r, cbx + 4, cby + 4, 18, 18, 0x070B10FFu);
            draw_border(r, cbx + 4, cby + 4, 18, 18, cb_hov ? 0x9CF8FFFFu : kColCyan);
            if (app.import_save) fill_rect(r, cbx + 8, cby + 8, 10, 10, kColTitleOrange);
            font.draw(static_cast<float>(cbx + 30), static_cast<float>(cby + 5), 0.88f,
                      busy ? kColTextDim : (cb_hov ? 0xFFFFFFFFu : kColText), "Import my RPCS3 save data");
        } else {
            font.draw_clipped(50, static_cast<float>(oy + 13), 0.83f, kColTextDim,
                              "Optional: RPCS3 DLC .rap & saves auto-detected.", 318.0f);
        }
        std::string dd = (env_u8("OVEREDV_PORTABLE_FALLBACK") == "1" ? "Portable folder read-only; using: " : "Data folder: ") + app.data_dir;
        font.draw_clipped(380, static_cast<float>(oy + 13), 0.83f, kColTextDim, dd, static_cast<float>(kWinW - 430));
        std::string cinfo = "Build tools: " + app.scan.compiler_msg;
        font.draw_clipped(50, static_cast<float>(oy + 41), 0.83f,
                          app.scan.compiler_ok ? 0x84C8DCFFu : kColAmber, cinfo, static_cast<float>(kWinW - 100));

        /* Bottom primary actions */
        const int by = 584;
        add_button(36, by, 128, 48, busy ? "SCANNING..." : "RE-SCAN", ACT_RESCAN, 0, !busy);
        add_button(174, by, 108, 48, "RESET", ACT_RESET_OVERRIDES, 0, has_overrides && !busy);
        add_button(292, by, 98, 48, "QUIT", ACT_QUIT, 0, true);
        if (app.scan.already_built) {
            add_button(kWinW - 442, by, 176, 48, "REBUILD GAME", ACT_START_BUILD, 0, app.scan.can_build && !busy);
            add_button(kWinW - 254, by, 218, 48, "LAUNCH OVEREDV", ACT_LAUNCH, 1, !busy);
        } else {
            add_button(kWinW - 274, by, 238, 48, "BUILD & PLAY", ACT_START_BUILD, 1, app.scan.can_build && !busy);
        }
    } else if (app.mode == ViewMode::Building) {
        draw_section_header(r, font, 36, 102, kWinW - 72, 24,
                            "2. RECOMPILING ARMORED CORE V LOCALLY", kColTitleOrange, 0.88f);
        font.draw(38, 132, 0.83f, kColTextDim,
                  "This runs once on your PC (typically 2-6 minutes). Progress is cached if you cancel.");

        /* Left column: 7-step checklist */
        static const char* kSteps[7] = {
            "Preparing Game Files",
            "Lifting PPU Code",
            "Lifting Firmware Modules",
            "Lifting SPU Programs",
            "Compiling Game Module",
            "Linking Game Module",
            "Finalizing Setup",
        };
        draw_bevel_panel(r, 36, 158, 300, 314, kColBorder);
        for (int i = 0; i < 7; ++i) {
            const int sy = 170 + i * 42;
            const bool done = (i < app.step_index);
            const bool curr = (i == app.step_index);
            if (curr) {
                fill_grad_v(r, 42, sy - 6, 288, 32, 0x203546FFu, 0x101E2BFFu);
                draw_border(r, 42, sy - 6, 288, 32, 0x3D6A86FFu);
                fill_rect(r, 43, sy - 5, 3, 30, kColTitleOrange);
            }
            uint32_t col = done ? kColGreen : (curr ? kColTitleOrange : kColTextDim);
            const char* tag = done ? "[OK]" : (curr ? "[>>]" : "[  ]");
            font.draw(52, static_cast<float>(sy + 2), 0.86f, col, tag);
            font.draw(96, static_cast<float>(sy + 2), 0.88f, curr ? kColText : col, kSteps[i], 228.0f);
        }

        /* Right column: progress bar + live console log */
        draw_bevel_panel(r, 352, 158, kWinW - 388, 108, kColBorderHi, kColTitleOrange);
        font.draw(368, 170, 1.0f, kColText, app.step_name.c_str(), 440.0f);
        font.draw(368, 194, 0.82f, kColTextDim,
                  app.progress_label.empty() ? app.step_detail.c_str() : app.progress_label.c_str(),
                  560.0f);

        const int bar_x = 368, bar_y = 224, bar_w = kWinW - 420, bar_h = 26;
        fill_rect(r, bar_x, bar_y, bar_w, bar_h, 0x06090DFFu);
        draw_border(r, bar_x, bar_y, bar_w, bar_h, kColCyanDim);
        const double overall = (static_cast<double>(app.step_index) + app.progress_frac) /
                               static_cast<double>(std::max(1, app.step_total));
        const int fill_w = static_cast<int>(std::round(std::clamp(overall, 0.0, 1.0) * (bar_w - 4)));
        if (fill_w > 0) {
            const int fmid = (bar_h - 4) / 2;
            fill_grad_v(r, bar_x + 2, bar_y + 2, fill_w, fmid, 0xFF9C42FFu, 0xC85814FFu);
            fill_grad_v(r, bar_x + 2, bar_y + 2 + fmid, fill_w, (bar_h - 4) - fmid, 0x9E420CFFu, 0xE06E1EFFu);
            fill_rect(r, bar_x + 2, bar_y + 2, fill_w, 1, 0xFFE6CC90u);
        }

        char pct_buf[64];
        if (app.eta_s >= 1.0) {
            int m = static_cast<int>(app.eta_s) / 60;
            int s = static_cast<int>(app.eta_s) % 60;
            std::snprintf(pct_buf, sizeof(pct_buf), "%d%%  |  Step ETA %dm %02ds",
                          static_cast<int>(std::round(overall * 100.0)), m, s);
        } else {
            std::snprintf(pct_buf, sizeof(pct_buf), "%d%%",
                          static_cast<int>(std::round(overall * 100.0)));
        }
        const float pw = font.measure(pct_buf, 0.84f);
        font.draw(static_cast<float>(bar_x + bar_w) - pw - 6.0f, 171.0f, 0.84f, kColCyan, pct_buf);

        /* Log box (word-wrapped with source-line color preserved) */
        fill_rect(r, 352, 276, kWinW - 388, 290, 0x070B10FFu);
        draw_border(r, 352, 276, kWinW - 388, 290, kColBorder);
        draw_section_header(r, font, 353, 277, kWinW - 390, 24, "BUILD LOG", kColCyan, 0.82f);
        std::vector<std::pair<std::string, uint32_t>> wrapped_build_log;
        const float blog_w = static_cast<float>(kWinW - 418);
        const int tail_raw = std::max(0, static_cast<int>(app.logs.size()) - 24);
        for (int i = tail_raw; i < static_cast<int>(app.logs.size()); ++i) {
            const std::string& raw = app.logs[static_cast<size_t>(i)];
            uint32_t lcol = kColTextDim;
            if (raw.rfind("==>", 0) == 0) lcol = kColCyan;
            else if (raw.rfind("ERROR:", 0) == 0) lcol = kColRed;
            auto segs = font.wrap(raw, 0.85f, blog_w);
            for (auto& s : segs) wrapped_build_log.emplace_back(std::move(s), lcol);
        }
        const int max_lines = 11;
        int start = std::max(0, static_cast<int>(wrapped_build_log.size()) - max_lines);
        for (int i = start; i < static_cast<int>(wrapped_build_log.size()); ++i) {
            const int ly = 310 + (i - start) * 22;
            const auto& entry = wrapped_build_log[static_cast<size_t>(i)];
            font.draw(364, static_cast<float>(ly), 0.85f, entry.second, entry.first.c_str());
        }

        add_button(kWinW - 216, 584, 180, 48, "CANCEL BUILD", ACT_CANCEL_BUILD, 2, true);
    } else if (app.mode == ViewMode::Done) {
        draw_bevel_panel(r, 64, 146, kWinW - 128, 368, kColGreen);
        draw_brackets(r, 70, 152, kWinW - 140, 356, 22, kColGreen);

        draw_acv_v_mark(r, (kWinW - 84) / 2, 174, 84, kColTitleOrange);
        const char* hdr = "OVEREDV IS READY TO PLAY";
        font.draw((kWinW - font.measure(hdr, 1.45f)) * 0.5f, 280, 1.45f, kColGreen, hdr);
        const char* sub = "Your local Armored Core V game module compiled and verified cleanly.";
        font.draw((kWinW - font.measure(sub, 0.94f)) * 0.5f, 320, 0.94f, kColText, sub);
        const char* sub2 = "Next screen: pick OVERED (Accounts / World / RPCS3), INDEPENDENT (No-Account), or Offline.";
        font.draw((kWinW - font.measure(sub2, 0.84f)) * 0.5f, 348, 0.84f, kColCyan, sub2);
        const char* sub3 = "Future launches skip setup automatically.";
        font.draw((kWinW - font.measure(sub3, 0.82f)) * 0.5f, 370, 0.82f, kColTextDim, sub3);
        if (!app.done_module.empty()) {
            std::string m = "Game module: " + app.done_module;
            const float mw = std::min(font.measure(m.c_str(), 0.83f), static_cast<float>(kWinW - 192));
            font.draw_clipped((static_cast<float>(kWinW) - mw) * 0.5f, 398, 0.83f, 0x76B8CEFFu, m, static_cast<float>(kWinW - 192));
        }
        add_button((kWinW - 280) / 2, 432, 280, 50, "LAUNCH OVEREDV", ACT_LAUNCH, 1, true);
        add_button(64, 584, 180, 48, "BACK TO SETUP", ACT_BACK_TO_SETUP, 0, true);
        add_button(kWinW - 184, 584, 120, 48, "CLOSE", ACT_QUIT, 0, true);
    } else {
        /* ViewMode::Error — large, word-wrapped, scrollable diagnostics for Steam Deck & desktop */
        const int card_x = 36, card_y = 104, card_w = kWinW - 72, card_h = 176;
        draw_bevel_panel(r, card_x, card_y, card_w, card_h, kColRed, kColRed);
        fill_rect(r, card_x + 1, card_y + 1, 5, card_h - 2, kColRed);

        font.draw(static_cast<float>(card_x + 20), static_cast<float>(card_y + 12), 1.20f, kColRed, "SETUP DID NOT FINISH");
        if (!app.step_name.empty()) {
            std::string st_lbl = "Failed during: " + app.step_name;
            const float sw = font.measure(st_lbl.c_str(), 0.88f);
            font.draw_clipped(static_cast<float>(card_x + card_w) - std::min(sw, 440.0f) - 18.0f,
                              static_cast<float>(card_y + 16), 0.88f, kColAmber, st_lbl, 440.0f);
        }

        const float err_wrap_w = static_cast<float>(card_w - 40);
        int ey = card_y + 44;
        const int ey_limit = card_y + card_h - 14;
        auto msg_lines = font.wrap(app.error_msg.empty() ? std::string("Build failed.") : app.error_msg, 1.00f, err_wrap_w);
        for (size_t i = 0; i < msg_lines.size() && ey + 22 <= ey_limit && i < 3; ++i) {
            font.draw(static_cast<float>(card_x + 20), static_cast<float>(ey), 1.00f, kColText, msg_lines[i].c_str());
            ey += 23;
        }
        if (!app.error_detail.empty() && ey + 20 <= ey_limit) {
            ey += 3;
            auto det_lines = font.wrap(app.error_detail, 0.88f, err_wrap_w);
            for (size_t i = 0; i < det_lines.size() && ey + 20 <= ey_limit; ++i) {
                font.draw(static_cast<float>(card_x + 20), static_cast<float>(ey), 0.88f, kColAmber, det_lines[i].c_str());
                ey += 20;
            }
        }

        /* Scrollable Build Log viewport */
        const int log_x = 36, log_y = 292, log_w = kWinW - 72, log_h = 278;
        fill_rect(r, log_x, log_y, log_w, log_h, 0x070B10FFu);
        draw_border(r, log_x, log_y, log_w, log_h, kColBorder);
        draw_section_header(r, font, log_x + 1, log_y + 1, log_w - 2, 26, "BUILD LOG", kColCyan, 0.84f);
        if (!app.error_log_path.empty()) {
            std::string lp = "Saved to: " + app.error_log_path;
            font.draw_clipped(static_cast<float>(log_x + 120), static_cast<float>(log_y + 7),
                              0.80f, kColTextDim, lp, static_cast<float>(log_w - 230));
        }

        const float log_text_w = static_cast<float>(log_w - 70);
        std::vector<std::pair<std::string, uint32_t>> wrapped_lines;
        wrapped_lines.reserve(app.logs.size() * 2 + 8);
        for (const auto& raw_ln : app.logs) {
            uint32_t col = kColText;
            if (raw_ln.rfind("ERROR:", 0) == 0) col = kColRed;
            else if (raw_ln.rfind("  ", 0) == 0) col = kColAmber;
            else if (raw_ln.rfind("==>", 0) == 0) col = kColCyan;
            else col = 0xB6C6D6FFu;
            auto segs = font.wrap(raw_ln, 0.88f, log_text_w);
            for (auto& s : segs) wrapped_lines.emplace_back(std::move(s), col);
        }
        if (wrapped_lines.empty()) {
            auto segs = font.wrap(app.error_msg + (app.error_detail.empty() ? "" : ("\n" + app.error_detail)),
                                  0.88f, log_text_w);
            for (auto& s : segs) wrapped_lines.emplace_back(std::move(s), kColAmber);
        }

        const int vis_lines = 10;
        const int total_lines = static_cast<int>(wrapped_lines.size());
        app.error_max_scroll = std::max(0, total_lines - vis_lines);
        app.error_scroll = std::clamp(app.error_scroll, 0, app.error_max_scroll);

        if (total_lines > vis_lines) {
            char sc_buf[64];
            std::snprintf(sc_buf, sizeof(sc_buf), "%d-%d/%d",
                          app.error_scroll + 1, std::min(total_lines, app.error_scroll + vis_lines), total_lines);
            const float scw = font.measure(sc_buf, 0.80f);
            font.draw(static_cast<float>(log_x + log_w - 52) - scw, static_cast<float>(log_y + 10),
                      0.80f, kColCyanDim, sc_buf);
        }

        fill_rect(r, log_x + 12, log_y + 32, log_w - 58, 1, 0x22303EFFu);
        for (int i = 0; i < vis_lines && (app.error_scroll + i) < total_lines; ++i) {
            const auto& entry = wrapped_lines[static_cast<size_t>(app.error_scroll + i)];
            font.draw(static_cast<float>(log_x + 14), static_cast<float>(log_y + 40 + i * 23),
                      0.88f, entry.second, entry.first.c_str());
        }

        /* Touch / trackpad friendly scroll buttons + scrollbar */
        const int sb_x = log_x + log_w - 40;
        add_button(sb_x, log_y + 34, 32, 34, "^", ACT_SCROLL_UP, 0, app.error_scroll > 0);
        add_button(sb_x, log_y + log_h - 42, 32, 34, "v", ACT_SCROLL_DOWN, 0, app.error_scroll < app.error_max_scroll);
        const int trk_y = log_y + 74;
        const int trk_h = log_h - 122;
        fill_rect(r, sb_x + 12, trk_y, 8, trk_h, 0x151D27FFu);
        if (total_lines > 0 && trk_h > 16) {
            const float frac_vis = std::min(1.0f, static_cast<float>(vis_lines) / static_cast<float>(total_lines));
            const int th_h = std::max(18, static_cast<int>(std::round(trk_h * frac_vis)));
            const float pos_f = (app.error_max_scroll > 0)
                ? (static_cast<float>(app.error_scroll) / static_cast<float>(app.error_max_scroll)) : 0.0f;
            const int th_y = trk_y + static_cast<int>(std::round((trk_h - th_h) * pos_f));
            fill_rect(r, sb_x + 11, th_y, 10, th_h, kColCyanDim);
        }

        const bool show_copied = (std::chrono::steady_clock::now() < app.copied_until);
        add_button(36, 586, 176, 48, "BACK TO SETUP", ACT_BACK_TO_SETUP, 0, true);
        add_button(224, 586, 156, 48, show_copied ? "COPIED!" : "COPY ERROR", ACT_COPY_ERROR, 0, true);
        add_button(392, 586, 144, 48, "OPEN LOG", ACT_OPEN_LOG, 0, !app.error_log_path.empty());
        add_button(kWinW - 226, 586, 190, 48, "RETRY BUILD", ACT_START_BUILD, 1, true);
    }

    SDL_RenderPresent(r);
}

#ifdef _WIN32
std::string win_exe_dir()
{
    std::vector<wchar_t> buf(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return ".";
    std::filesystem::path p(std::wstring(buf.data(), n));
    return wide_to_utf8(p.parent_path().wstring());
}

std::map<std::string, std::string> parse_acv_env_win(const std::filesystem::path& env_path)
{
    std::map<std::string, std::string> out;
    std::ifstream f(env_path);
    if (!f) return out;
    std::string raw;
    while (std::getline(f, raw)) {
        while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n')) raw.pop_back();
        size_t s = raw.find_first_not_of(" \t");
        if (s == std::string::npos || raw[s] == '#') continue;
        std::string line = raw.substr(s);
        if (line.rfind("export ", 0) == 0) line = line.substr(7);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        size_t vs = v.find_first_not_of(" \t");
        if (vs != std::string::npos) v = v.substr(vs);
        /* Unescape POSIX single-quoted strings written by overedv_builder.py */
        if (v.size() >= 2 && v.front() == '\'' && v.back() == '\'') {
            v = v.substr(1, v.size() - 2);
            size_t pos = 0;
            while ((pos = v.find("'\"'\"'", pos)) != std::string::npos) {
                v.replace(pos, 5, "'");
                pos += 1;
            }
        } else if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
            v = v.substr(1, v.size() - 2);
        }
        if (!k.empty()) out[k] = v;
    }
    return out;
}

bool win_game_ready(const std::filesystem::path& data_dir,
                    std::map<std::string, std::string>& env_out)
{
    namespace fs = std::filesystem;
    env_out = parse_acv_env_win(data_dir / "gamedata" / "acv_paths.env");
    std::error_code ec;
    auto pick = [&](const char* key, const fs::path& fallback) -> std::string {
        auto it = env_out.find(key);
        if (it != env_out.end() && !it->second.empty() &&
            fs::is_regular_file(utf8_to_wide(it->second), ec)) {
            return it->second;
        }
        return wide_to_utf8(fallback.wstring());
    };
    std::string mod   = pick("PS3_GAME_MODULE", data_dir / "overedv_game.dll");
    std::string eboot = pick("ACV_EBOOT", data_dir / "work" / "game" / "EBOOT.elf");
    std::string sre   = pick("PS3_LIBSRE_IMAGE", data_dir / "work" / "libsre" / "libsre_image.bin");
    std::string jq    = pick("PS3_LIBSPURS_JQ_IMAGE", data_dir / "work" / "libspurs_jq" / "libspurs_jq_image.bin");
    std::string vfs   = env_out.count("PS3_VFS_ROOT") ? env_out["PS3_VFS_ROOT"] : "";
    if ((vfs.empty() || !fs::is_directory(fs::path(utf8_to_wide(vfs)) / "PS3_GAME", ec)) &&
        fs::is_directory(data_dir / "gamedata" / "PS3_GAME", ec)) {
        vfs = wide_to_utf8((data_dir / "gamedata").wstring());
    }
    if (!fs::is_regular_file(utf8_to_wide(mod), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(eboot), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(sre), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(jq), ec)) return false;
    if (vfs.empty() || !fs::is_directory(fs::path(utf8_to_wide(vfs)) / "PS3_GAME", ec)) return false;
    /* If built by Setup Wizard, ensure manifest matches current ABI & SPU schema (e.g. lifted fmod_msmp3). */
    const fs::path mf_path = fs::path(utf8_to_wide(mod)).parent_path() / "build_manifest.json";
    if (fs::is_regular_file(mf_path, ec)) {
        std::ifstream mf_in(mf_path, std::ios::binary);
        if (!mf_in) return false;
        std::string mf_txt((std::istreambuf_iterator<char>(mf_in)), std::istreambuf_iterator<char>());
        constexpr int kExpectedSplitAbi  = 4;
        constexpr int kExpectedSpuSchema = 4;
        if (static_cast<int>(json_get_number(mf_txt, "abi", 0.0)) != kExpectedSplitAbi ||
            static_cast<int>(json_get_number(mf_txt, "spu_schema", 0.0)) != kExpectedSpuSchema) {
            return false;
        }
    }
    env_out["PS3_GAME_MODULE"] = mod;
    env_out["ACV_EBOOT"] = eboot;
    env_out["PS3_LIBSRE_IMAGE"] = sre;
    env_out["PS3_LIBSPURS_JQ_IMAGE"] = jq;
    env_out["PS3_VFS_ROOT"] = vfs;
    return true;
}

enum class WinUpdateResult { NoOp, Applied, FailedPreserved, FailedCorrupt };

// Setup owns replacement because the game host has already exited. Keep a
// rollback copy of every existing binary until the entire copy phase commits.
WinUpdateResult win_apply_pending_update(const std::filesystem::path &data_dir, const std::filesystem::path &exe_dir)
{
    namespace fs = std::filesystem;
    const fs::path stage = data_dir / L"update_stage", pending = stage / L"update.pending";
    // Image renames must stay on the installation volume, even when data is
    // stored on a different drive (e.g. LOCALAPPDATA versus a games drive).
    const fs::path backup = exe_dir / L"OveredV.update.rollback";
    const fs::path old_exe = exe_dir / L"OveredV.exe.old";
    auto is_name_surrogate_reparse = [](const fs::path &p) -> bool
    {
        const DWORD a = GetFileAttributesW(p.c_str());
        if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_REPARSE_POINT))
            return false;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(p.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE)
            return true;
        FindClose(h);
        // Only treat name-surrogate reparse tags (symlinks/junctions/mount points) as links;
        // ignore benign cloud-sync tags (e.g. OneDrive Files On-Demand).
        return (fd.dwReserved0 & 0x20000000u) != 0 ||
               fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK ||
               fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;
    };
    auto safe_ancestors = [&](fs::path p)
    {
        while (!p.empty())
        {
            if (is_name_surrogate_reparse(p))
                return false;
            const auto parent = p.parent_path();
            if (parent == p)
                break;
            p = parent;
        }
        return true;
    };
    std::error_code ec;
    auto cleanup_committed_backup = [&]() {
        std::error_code cleanup_ec;
        if (!fs::is_regular_file(backup / L"update.applied", cleanup_ec) ||
            is_name_surrogate_reparse(backup / L"update.applied"))
            return;
        bool complete = true;
        for (fs::directory_iterator it(backup, cleanup_ec), end; !cleanup_ec && it != end; it.increment(cleanup_ec)) {
            if (it->path().filename() == L"update.applied") continue;
            std::error_code remove_ec;
            fs::remove_all(it->path(), remove_ec);
            if (remove_ec) complete = false;
        }
        if (complete && !cleanup_ec) {
            fs::remove(backup / L"update.applied", cleanup_ec);
            if (!cleanup_ec) fs::remove(backup, cleanup_ec);
        }
    };
    // Self-heal an interrupted prior apply before deciding whether any update is pending.
    if (!is_name_surrogate_reparse(backup) && fs::is_directory(backup, ec) &&
        !fs::exists(backup / L"update.applied", ec))
    {
        std::error_code rec_ec;
        for (fs::recursive_directory_iterator it(backup, rec_ec), end; !rec_ec && it != end; it.increment(rec_ec)) {
            if (it->is_regular_file(rec_ec)) {
                const fs::path rel = it->path().lexically_relative(backup);
                const fs::path dst = exe_dir / rel;
                fs::create_directories(dst.parent_path(), rec_ec);
                fs::remove(dst, rec_ec);
                fs::rename(it->path(), dst, rec_ec);
            }
        }
        if (!is_name_surrogate_reparse(old_exe) && fs::is_regular_file(old_exe, rec_ec) &&
            !fs::exists(exe_dir / L"OveredV.exe", rec_ec))
        {
            fs::rename(old_exe, exe_dir / L"OveredV.exe", rec_ec);
        }
        fs::remove_all(backup, rec_ec);
    }
    cleanup_committed_backup();
    if (!is_name_surrogate_reparse(old_exe) &&
        (!fs::exists(backup, ec) || fs::exists(backup / L"update.applied", ec)))
        fs::remove(old_exe, ec);

    ec.clear();
    if (!fs::exists(pending, ec))
        return WinUpdateResult::NoOp;

    // Never follow a symlink/junction during update application.
    if (!safe_ancestors(stage) || !safe_ancestors(exe_dir) || !safe_ancestors(backup))
    {
        fs::remove(pending, ec);
        MessageBoxW(nullptr,
                    L"Update skipped: a directory in the install or data path is a symlink or junction. Existing binaries were preserved.",
                    L"OveredV Update", MB_OK | MB_ICONWARNING);
        return WinUpdateResult::FailedPreserved;
    }
    bool rollback_ok = true, own_backup = false;
    std::vector<fs::path> installed, backed;
    const fs::path unpacked = stage / L"unpacked";
    auto fail = [&](const wchar_t *why) -> WinUpdateResult
    {
        for (auto it = installed.rbegin(); it != installed.rend(); ++it)
        {
            ec.clear();
            fs::remove(exe_dir / *it, ec);
            if (ec)
                rollback_ok = false;
        }
        for (auto it = backed.rbegin(); it != backed.rend(); ++it)
        {
            ec.clear();
            const fs::path from = _wcsicmp(it->c_str(), L"OveredV.exe") == 0 ? old_exe : backup / *it;
            fs::rename(from, exe_dir / *it, ec);
            if (ec)
                rollback_ok = false;
        }
        ec.clear();
        fs::remove(pending, ec);
        if (rollback_ok)
        {
            ec.clear();
            fs::remove_all(stage, ec);
            if (own_backup) { ec.clear(); fs::remove_all(backup, ec); }
        }
        std::wstring msg = why;
        msg += rollback_ok ? L"\n\nExisting binaries were preserved. Download the release again."
                           : L"\n\nRollback was incomplete. Recovery files remain beside the installation in "
                             L"OveredV.update.rollback and OveredV.exe.old.";
        MessageBoxW(nullptr, msg.c_str(), L"OveredV Update Failed", MB_OK | MB_ICONERROR);
        return rollback_ok ? WinUpdateResult::FailedPreserved : WinUpdateResult::FailedCorrupt;
    };
    try
    {
        if (is_name_surrogate_reparse(pending) || !fs::is_regular_file(fs::symlink_status(pending)) ||
            fs::file_size(pending) > 1024)
            return fail(L"Invalid update.pending metadata.");
        std::ifstream f(pending, std::ios::binary);
        std::map<std::string, std::string> fields;
        std::string line;
        while (std::getline(f, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const size_t eq = line.find('=');
            if (eq == std::string::npos || !fields.emplace(line.substr(0, eq), line.substr(eq + 1)).second)
                return fail(L"Malformed update metadata.");
        }
        const std::string sha = fields["sha256"];
        if (!f.eof() || fields.size() != 3 || fields["tag"].empty() || fields["zip"] != "OveredV-win64.zip" ||
            sha.size() != 64 ||
            !std::all_of(sha.begin(), sha.end(),
                         [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
            return fail(L"Invalid update tag, checksum, or ZIP name.");
        const fs::path zip = stage / L"OveredV-win64.zip";
        if (is_name_surrogate_reparse(zip) || !fs::is_regular_file(fs::symlink_status(zip)))
            return fail(L"Update ZIP is not a regular file.");
        uint64_t size = 0;
        std::string actual;
        if (!SetupApp::sha256_file_info(zip, size, actual) || actual != sha)
            return fail(L"Update ZIP SHA-256 verification failed.");
        if (!acv::update_archive_preflight(path_u8(zip)))
            return fail(L"Update ZIP contains unsafe or unsupported archive entries.");
        if (fs::exists(unpacked, ec)) {
            if (is_name_surrogate_reparse(unpacked))
                return fail(L"Update extraction directory is a reparse point.");
            fs::remove_all(unpacked, ec);
        }
        if (fs::exists(backup, ec))
            return fail(L"Stale rollback directory could not be cleared.");
        fs::create_directory(unpacked);
        auto win_sys32_tool = [](const wchar_t *name)
        {
            wchar_t system[MAX_PATH];
            const UINT n = GetSystemDirectoryW(system, MAX_PATH);
            return n && n < MAX_PATH ? fs::path(system) / name : fs::path();
        };
        const fs::path tar = win_sys32_tool(L"tar.exe");
        if (tar.empty())
            return fail(L"Windows tar.exe was not found.");
        std::wstring cmd = quote_win_arg_w(tar.wstring()) + L" -xf " + quote_win_arg_w(zip.wstring()) +
                           L" -C " + quote_win_arg_w(unpacked.wstring());
        std::vector<wchar_t> args(cmd.begin(), cmd.end());
        args.push_back(0);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(tar.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                            nullptr, &si, &pi))
            return fail(L"Could not start Windows tar.exe.");
        const DWORD waited = WaitForSingleObject(pi.hProcess, 60000);
        DWORD result = 1;
        if (waited == WAIT_OBJECT_0)
            GetExitCodeProcess(pi.hProcess, &result);
        else
        {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (result)
            return fail(L"ZIP extraction failed or timed out.");
        std::vector<fs::path> files;
        for (const auto &item : fs::recursive_directory_iterator(unpacked))
        {
            const fs::path rel = item.path().lexically_relative(unpacked);
            const auto u = rel.generic_u8string();
            std::string name(u.begin(), u.end());
            const bool dir = item.is_directory();
            if (dir)
                name += '/';
            if (is_name_surrogate_reparse(item.path()) || !acv::update_archive_path_allowed(name) ||
                (!dir && !item.is_regular_file()))
                return fail(L"Unsafe path in extracted update.");
            if (!dir)
            {
                const fs::path target = exe_dir / rel;
                if (!safe_ancestors(target))
                    return fail(L"An installation destination is a reparse point.");
                if (fs::exists(target) && !fs::is_regular_file(target))
                    return fail(L"Installation destination is not a regular file.");
                files.push_back(rel);
            }
        }
        if (files.empty() || !fs::is_regular_file(unpacked / L"OveredV.exe"))
            return fail(L"Update is missing OveredV.exe.");
        // Move installed files to rollback storage, including mapped DLLs.
        // Windows permits image renames while those images are still mapped.
        own_backup=fs::create_directory(backup);
        if(!own_backup) return fail(L"Could not reserve rollback directory.");
        for (const auto &rel : files)
        {
            const fs::path target = exe_dir / rel;
            fs::create_directories(target.parent_path());
            if (fs::exists(target))
            {
                if (_wcsicmp(rel.c_str(), L"OveredV.exe") == 0)
                    fs::rename(target, old_exe);
                else
                {
                    fs::create_directories((backup / rel).parent_path());
                    fs::rename(target, backup / rel);
                }
                backed.push_back(rel);
            }
            installed.push_back(rel);
            fs::copy_file(unpacked / rel, target);
        }
        // Commit before cleanup: mapped old DLLs may survive until setup exits.
        fs::remove(pending);
        installed.clear();
        backed.clear();
        std::ofstream(backup / L"update.applied") << "applied\n";
        cleanup_committed_backup();
        ec.clear(); fs::remove_all(stage, ec);
        return WinUpdateResult::Applied;
    }
    catch (const std::exception &)
    {
        return fail(L"Update could not be applied (file access or disk error).");
    }
}

bool win_relaunch_updated_setup(const std::filesystem::path &exe_dir, bool skip_menu,
                                const std::vector<std::string> &extra_args)
{
    const auto exe = exe_dir / L"OveredV.exe";
    std::wstring cmd = quote_win_arg_w(exe.wstring());
    for (const auto &arg : extra_args)
        cmd += L" " + quote_win_arg_w(utf8_to_wide(arg));
    std::vector<wchar_t> args(cmd.begin(), cmd.end());
    args.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    auto clear_if_launcher_owned = [](const wchar_t *val_key, const wchar_t *own_key) {
        wchar_t buf[8]{};
        if (GetEnvironmentVariableW(own_key, buf, 8) == 1 && buf[0] == L'1')
            SetEnvironmentVariableW(val_key, nullptr);
    };
    clear_if_launcher_owned(L"PAD_KEYS", L"ACV_LAUNCHER_PAD_KEYS");
    clear_if_launcher_owned(L"PAD_MAP",  L"ACV_LAUNCHER_PAD_MAP");
    clear_if_launcher_owned(L"ACV_JQ_NATIVE", L"ACV_LAUNCHER_JQ_NATIVE");
    for (const wchar_t *key : {L"ACV_SKIP_MENU",    L"PAD_FILE",
                               L"ACV_AUTOPAD",      L"RPCN_PASSWORD",
                               L"RPCN_TOKEN",       L"RPCN_SERVER",
                               L"RPCN_USERNAME",    L"RPCN_INSECURE_TLS",
                               L"PSNR_SERVER",      L"PS3_NET_ONLINE",
                               L"PS3_NP_ONLINE_ID", L"ACV_NET_MODE",
                               L"ACV_SERVER_PROTO", L"ACV_SERVER_HOST",
                               L"ACV_SERVER_PORT",  L"RSX_SCALE",
                               L"RSX_AA",           L"RSX_OUTFILTER",
                               L"RSX_ANISO",        L"ACV_60FPS",
                               L"ACV_SP_60FPS",     L"ACV_LAUNCHER_PAD_KEYS",
                               L"ACV_LAUNCHER_PAD_MAP", L"ACV_LAUNCHER_JQ_NATIVE"})
        SetEnvironmentVariableW(key, nullptr);
    SetEnvironmentVariableW(L"ACV_SKIP_MENU", skip_menu ? L"1" : L"0");
    SetEnvironmentVariableW(L"ACV_INTERNAL_REEXEC", L"1");
    if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr, exe_dir.c_str(), &si,
                        &pi))
    {
        MessageBoxW(nullptr, L"Could not restart OveredV. Please start OveredV.exe manually.",
                    L"OveredV Update", MB_OK | MB_ICONERROR);
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

int win_launch_host(const std::filesystem::path& host_exe,
                    const std::filesystem::path& data_dir,
                    const std::filesystem::path& src_root,
                    const std::string& python_bin,
                    const std::map<std::string, std::string>& env_map,
                    const std::vector<std::string>& extra_args)
{
    namespace fs = std::filesystem;
    auto set_ev = [](const char* k, const std::string& v) {
        if (!v.empty()) SetEnvironmentVariableW(utf8_to_wide(k).c_str(), utf8_to_wide(v).c_str());
    };
    auto set_ev_default = [](const char* k, const std::string& v) {
        std::wstring wk = utf8_to_wide(k);
        if (GetEnvironmentVariableW(wk.c_str(), nullptr, 0) == 0 && !v.empty()) {
            SetEnvironmentVariableW(wk.c_str(), utf8_to_wide(v).c_str());
        }
    };

    set_ev("OVEREDV_DATA_DIR", path_u8(data_dir));
    set_ev("OVEREDV_APP_DIR", win_exe_dir());
    set_ev("OVEREDV_PORTABLE_MODE", env_u8("OVEREDV_PORTABLE_MODE").empty() ? "standard" : env_u8("OVEREDV_PORTABLE_MODE"));
    const fs::path gd = data_dir / "gamedata";
    std::error_code ec;
    fs::create_directories(gd / "dev_hdd0", ec);
    fs::create_directories(gd / "dev_hdd1", ec);
    fs::create_directories(gd / "savedata", ec);
    fs::create_directories(data_dir / "shader_cache", ec);

    for (const auto& kv : env_map) set_ev(kv.first.c_str(), kv.second);
    set_ev("LC_NUMERIC", "C");
    set_ev_default("PS3_HDD0_ROOT", wide_to_utf8((gd / "dev_hdd0").wstring()));
    set_ev_default("PS3_HDD1_ROOT", wide_to_utf8((gd / "dev_hdd1").wstring()));
    set_ev_default("PS3_SAVEDATA_ROOT", wide_to_utf8((gd / "savedata").wstring()));
    set_ev_default("PS3_SHADER_CACHE", wide_to_utf8((data_dir / "shader_cache").wstring()));
    if (fs::is_directory(gd / "dev_flash", ec)) {
        set_ev_default("PS3_DEV_FLASH", wide_to_utf8((gd / "dev_flash").wstring()));
    }
    set_ev_default("PS3_TITLE", "OveredV - Armored Core V");

    /* Required ACV BLUS30516 v01.03 runtime settings */
    set_ev_default("PS3_VERBOSE", "0");
    set_ev("SPU_INTERP_UNLIFTED", "1");
    set_ev_default("AUDIO_LAG_BLOCKS", "2");
    set_ev("YDKJ_NO_REENTRY_ISO", "1");
    set_ev("SPURS_PM_SONY_ABI", "1");
    set_ev("SPURS_PM_YIELD_AFTER", "64");
    set_ev_default("SPURS_BOOST_MULTI_SPUS", "4");
    set_ev_default("SPURS_ROUND_NOTIFY_SKIP", "40459180,01D7A980,01D7AA00");
    set_ev_default("GCM_JUMP_PARK_WAIT_MS", "3000");
    set_ev_default("RSX_WRITE_COLOR_MAX_LOCAL_PX", "65536");
    set_ev("LIBSRE_LLE", "1");
    set_ev("LIBSRE_LLE_ONLY",
           "0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,"
           "C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F");

    /* Optional DLC .rap -> PS3_RIF_KEY (check all 3 canonical locations) */
    const std::string rap_name = "UP0700-BLUS30516_00-ACVDLC0000010000.rap";
    std::vector<fs::path> rap_cands = {
        gd / "exdata" / rap_name,
        gd / "dev_hdd0" / "home" / "00000001" / "exdata" / rap_name,
    };
    std::string rpcs3_dir_env = env_u8("RPCS3_DIR");
    if (rpcs3_dir_env.empty() && env_map.count("RPCS3_DIR")) rpcs3_dir_env = env_map.at("RPCS3_DIR");
    if (!rpcs3_dir_env.empty()) {
        rap_cands.push_back(fs::path(utf8_to_wide(rpcs3_dir_env)) / "dev_hdd0" / "home" / "00000001" / "exdata" / rap_name);
    }
    fs::path rap;
    for (const auto& c : rap_cands) {
        if (fs::is_regular_file(c, ec)) {
            rap = c;
            break;
        }
    }
    const fs::path rap_py = src_root / "scripts" / "rap2rifkey.py";
    if (GetEnvironmentVariableW(L"PS3_RIF_KEY", nullptr, 0) == 0 &&
        !rap.empty() && fs::is_regular_file(rap_py, ec)) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (CreatePipe(&rd, &wr, &sa, 0)) {
            SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
            std::wstring cmd = quote_win_arg_w(utf8_to_wide(python_bin)) + L" -E -B -X utf8 " +
                               quote_win_arg_w(rap_py.wstring()) + L" " +
                               quote_win_arg_w(rap.wstring()) + L" --hex";
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
            si.hStdOutput = wr;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> mcmd(cmd.begin(), cmd.end());
            mcmd.push_back(L'\0');
            BOOL ok = CreateProcessW(nullptr, mcmd.data(), nullptr, nullptr, TRUE,
                                     CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
            CloseHandle(wr);
            if (ok) {
                std::string hex;
                char buf[128];
                DWORD nr = 0;
                while (ReadFile(rd, buf, sizeof(buf), &nr, nullptr) && nr > 0) hex.append(buf, nr);
                WaitForSingleObject(pi.hProcess, 5000);
                DWORD ec2 = 1;
                GetExitCodeProcess(pi.hProcess, &ec2);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                while (!hex.empty() && (hex.back() == '\r' || hex.back() == '\n' || hex.back() == ' ')) hex.pop_back();
                if (ec2 == 0 && hex.size() == 32) set_ev("PS3_RIF_KEY", hex);
            }
            CloseHandle(rd);
        }
    }

    std::wstring cmd = quote_win_arg_w(host_exe.wstring()) + L" " +
                       quote_win_arg_w(utf8_to_wide(env_map.at("ACV_EBOOT")));
    for (const auto& a : extra_args) cmd += L" " + quote_win_arg_w(utf8_to_wide(a));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    HANDLE h_log = INVALID_HANDLE_VALUE;
    DWORD flags = 0;
    BOOL inherit = FALSE;
    const fs::path log_path = data_dir / "overedv.log";
    const fs::path prev_log = data_dir / "overedv.prev.log";
    set_ev("OVEREDV_LOG_PATH", path_u8(log_path));
    set_ev("OVEREDV_PREV_LOG_PATH", path_u8(prev_log));
    const bool reexec = env_u8("ACV_INTERNAL_REEXEC") == "1";
    const DWORD log_attributes = GetFileAttributesW(log_path.c_str());
    const bool log_safe = log_attributes == INVALID_FILE_ATTRIBUTES ||
        !(log_attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    bool append_log = reexec;
    if (GetConsoleWindow() == nullptr && log_safe) {
        if (!reexec && log_attributes != INVALID_FILE_ATTRIBUTES &&
            !MoveFileExW(log_path.c_str(), prev_log.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            // Preserve the prior session when rotation is blocked (e.g. a locked log).
            append_log = true;
        } else if (!reexec && log_attributes != INVALID_FILE_ATTRIBUTES) {
            // Rotation already succeeded above.
            // Retain only the final 8 MiB without loading an unbounded log into RAM.
            std::ifstream input(prev_log, std::ios::binary | std::ios::ate);
            constexpr std::streamoff cap = 8388608;
            if (input && input.tellg() > cap) {
                input.seekg(-cap, std::ios::end);
                std::string tail(static_cast<size_t>(cap), '\0');
                input.read(tail.data(), static_cast<std::streamsize>(tail.size()));
                const bool read_ok = input.gcount() == static_cast<std::streamsize>(tail.size());
                input.close();
                if (read_ok) {
                    std::ofstream output(prev_log, std::ios::binary | std::ios::trunc);
                    output.write(tail.data(), static_cast<std::streamsize>(tail.size()));
                }
            }
        }
        SECURITY_ATTRIBUTES sa_log{sizeof(sa_log), nullptr, TRUE};
        h_log = CreateFileW(log_path.wstring().c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa_log,
                            append_log ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (append_log && h_log != INVALID_HANDLE_VALUE) SetFilePointer(h_log, 0, nullptr, FILE_END);
        if (h_log != INVALID_HANDLE_VALUE) {
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = INVALID_HANDLE_VALUE;
            si.hStdOutput = h_log;
            si.hStdError = h_log;
            inherit = TRUE;
        }
        flags = CREATE_NO_WINDOW;
    }
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mcmd(cmd.begin(), cmd.end());
    mcmd.push_back(L'\0');
    std::wstring wcwd = data_dir.wstring();
    BOOL launched = CreateProcessW(host_exe.wstring().c_str(), mcmd.data(), nullptr, nullptr, inherit,
                                   flags, nullptr, wcwd.c_str(), &si, &pi);
    if (h_log != INVALID_HANDLE_VALUE) CloseHandle(h_log);
    if (!launched) {
        const DWORD le = GetLastError();
        std::wstring msg = L"Failed to launch OveredV-Host.exe (Windows error " + std::to_wstring(le) +
                           L").\n\nPath: " + host_exe.wstring() +
                           L"\nMake sure the full zip was extracted and antivirus did not quarantine bin\\OveredV-Host.exe.";
        MessageBoxW(nullptr, msg.c_str(), L"OveredV - Launch Failed", MB_OK | MB_ICONERROR);
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec_host = 0;
    GetExitCodeProcess(pi.hProcess, &ec_host);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (ec_host == 46)
    {
        std::vector<std::string> setup_args = extra_args;
        setup_args.push_back("--setup");
        return win_relaunch_updated_setup(host_exe.parent_path().parent_path(), false, setup_args)
                   ? 0
                   : 1;
    }
    if (ec_host == 44 || ec_host == 45)
    {
        return win_relaunch_updated_setup(host_exe.parent_path().parent_path(), ec_host == 45, extra_args)
                   ? 0
                   : 1;
    }
    if (ec_host == 43)
    {
        const auto exe_dir = host_exe.parent_path().parent_path();
        const auto res = win_apply_pending_update(data_dir, exe_dir);
        if (res == WinUpdateResult::FailedCorrupt)
            return 1;
        return win_relaunch_updated_setup(exe_dir, false, extra_args) ? 0 : 1;
    }
    if (ec_host != 0 && GetConsoleWindow() == nullptr) {
        std::string tail;
        std::ifstream lf(log_path, std::ios::binary);
        if (lf) {
            lf.seekg(0, std::ios::end);
            const std::streamoff sz = lf.tellg();
            const std::streamoff take = std::min<std::streamoff>(sz, 1200);
            if (take > 0) {
                lf.seekg(sz - take, std::ios::beg);
                tail.resize(static_cast<size_t>(take));
                lf.read(tail.data(), take);
            }
        }
        std::wstring msg = L"OveredV exited unexpectedly (code " + std::to_wstring(ec_host) +
                           L").\n\nFull log: " + log_path.wstring() +
                           L"\nTip: Run OveredV.exe --setup to verify or rebuild game files.";
        if (!tail.empty()) {
            msg += L"\n\nLast log output:\n" + utf8_to_wide(tail);
        }
        MessageBoxW(nullptr, msg.c_str(), L"OveredV - Runtime Error", MB_OK | MB_ICONERROR);
    }
    return static_cast<int>(ec_host);
}
#endif

} // namespace

int main(int argc, char** argv)
{
    std::setlocale(LC_NUMERIC, "C");
#ifdef _WIN32
    /* Enable PerMonitorV2 DPI awareness even if launched without embedded manifest. */
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiFn = BOOL(WINAPI*)(HANDLE);
        auto fn = reinterpret_cast<SetDpiFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
        if (fn) fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4))); /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
    }
#endif
    SetupApp app;
    std::string screenshot_path;
    std::string mock_state;
    bool force_setup = false;
    bool portable_cli = false;
    std::vector<std::string> game_args;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](std::string& dst) {
            if (i + 1 < argc) dst = argv[++i];
        };
        if (a == "-h" || a == "--help") {
            std::printf("Usage: overedv-setup [--setup] [--portable] [--src-root DIR] [--ps3recomp DIR] [--data-dir DIR] [--python BIN]\n");
            return 0;
        } else if (a == "--setup" || a == "--reconfigure") force_setup = true;
        else if (a == "--portable") portable_cli = true;
        else if (a == "--python") { need(app.python_bin); app.python_explicit = true; }
        else if (a == "--builder") need(app.builder_script);
        else if (a == "--src-root") need(app.src_root);
        else if (a == "--ps3recomp") need(app.ps3recomp_dir);
        else if (a == "--data-dir") need(app.data_dir);
        else if (a == "--screenshot") need(screenshot_path);
        else if (a == "--mock-state") need(mock_state);
        else game_args.push_back(a);
    }

#ifdef _WIN32
    const std::string exe_dir = win_exe_dir();
    if (app.src_root.empty()) app.src_root = exe_dir;
#else
    if (app.src_root.empty()) app.src_root = ".";
#endif
    if (app.builder_script.empty()) app.builder_script = app.src_root + "/scripts/overedv_builder.py";
    namespace fs = std::filesystem;
    std::error_code path_ec;
    acv::DataDirInputs paths;
    paths.env_override = env_u8("OVEREDV_DATA_DIR");
    // --data-dir remains an explicit setup override, below the environment override.
    if (paths.env_override.empty()) paths.env_override = app.data_dir;
#ifdef _WIN32
    paths.app_dir = exe_dir;
    paths.standard_dir = path_u8(u8_path(env_u8("LOCALAPPDATA")) / "OveredV");
    paths.legacy_sibling = fs::is_regular_file(u8_path(exe_dir) / "overedv_game.dll", path_ec);
#else
    const std::string image = env_u8("APPIMAGE");
    fs::path executable = image.empty() ? fs::read_symlink("/proc/self/exe", path_ec) : fs::canonical(u8_path(image), path_ec);
    paths.app_dir = path_u8(executable.parent_path());
    const auto appdir = u8_path(paths.app_dir);
    paths.legacy_sibling = fs::is_regular_file(appdir / "overedv_game.so", path_ec) || fs::is_regular_file(appdir / "gamedata/acv_paths.env", path_ec);
    const std::string xdg = env_u8("XDG_DATA_HOME");
    std::string home = env_u8("APPIMAGE_ORIGINAL_HOME");
    if (home.empty()) home = env_u8("HOME");
    paths.standard_dir = path_u8((xdg.empty() ? u8_path(home) / ".local/share" : u8_path(xdg)) / "OveredV");
    fs::path image_home = executable; image_home += ".home";
    if (!image.empty() && fs::is_directory(image_home, path_ec)) {
        if (!fs::is_regular_file(image_home / "overedv_game.so", path_ec) && !fs::is_directory(image_home / "gamedata", path_ec)) image_home /= "OveredV";
        paths.appimage_home_dir = path_u8(image_home);
    }
#endif
    paths.portable_cli = portable_cli;
    paths.portable_txt = fs::is_regular_file(u8_path(paths.app_dir) / "portable.txt", path_ec);
    paths.portable_target_writable = setup_writable_probe(paths.app_dir);
    if (!paths.portable_cli && !paths.portable_txt && !paths.appimage_home_dir.empty()) {
        fs::path home_dir = u8_path(paths.appimage_home_dir);
        if (!fs::is_directory(home_dir, path_ec)) home_dir = home_dir.parent_path();
        paths.portable_target_writable = setup_writable_probe(path_u8(home_dir));
    }
    auto resolved = acv::resolve_data_dir_precedence(paths);
    // AppRun already exported its final selection; preserve its mode/fallback.
    if (!paths.env_override.empty() && !env_u8("OVEREDV_PORTABLE_MODE").empty())
        resolved.portable_mode = env_u8("OVEREDV_PORTABLE_MODE");
    resolved.portable_fallback = resolved.portable_fallback || env_u8("OVEREDV_PORTABLE_FALLBACK") == "1";
    app.data_dir = resolved.data_dir;
    fs::create_directories(u8_path(app.data_dir), path_ec);
    auto absolute_data = fs::weakly_canonical(u8_path(app.data_dir), path_ec);
    if (!path_ec) app.data_dir = path_u8(absolute_data);
    setup_export("OVEREDV_DATA_DIR", app.data_dir);
    setup_export("OVEREDV_APP_DIR", paths.app_dir);
    setup_export("OVEREDV_PORTABLE_MODE", resolved.portable_mode);
    setup_export("OVEREDV_PORTABLE_FALLBACK", resolved.portable_fallback ? "1" : "0");

#ifdef _WIN32
    {
        const auto upd_res = win_apply_pending_update(u8_path(app.data_dir), u8_path(exe_dir));
        if (upd_res == WinUpdateResult::FailedCorrupt)
            return 1;
        if (upd_res == WinUpdateResult::Applied)
            return win_relaunch_updated_setup(u8_path(exe_dir), false, game_args) ? 0 : 1;
    }
    std::error_code win_ec;
    const std::filesystem::path win_host_exe = std::filesystem::path(utf8_to_wide(exe_dir)) / "bin" / "OveredV-Host.exe";
    const bool has_win_host = std::filesystem::is_regular_file(win_host_exe, win_ec);
    if (has_win_host && !force_setup && screenshot_path.empty()) {
        std::map<std::string, std::string> env_map;
        const std::filesystem::path dd(utf8_to_wide(app.data_dir));
        if (win_game_ready(dd, env_map)) {
            const std::filesystem::path cached_py = dd / "tools" / "python" / "python.exe";
            std::string py_use = std::filesystem::is_regular_file(cached_py, win_ec)
                ? wide_to_utf8(cached_py.wstring()) : app.python_bin;
            return win_launch_host(win_host_exe, dd, std::filesystem::path(utf8_to_wide(app.src_root)),
                                   py_use, env_map, game_args);
        }
    }
#else
    (void)force_setup;
    (void)game_args;
#endif

    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "overedv-setup: SDL_Init failed: %s\n", SDL_GetError());
#ifdef _WIN32
            MessageBoxW(nullptr, (L"SDL video initialization failed:\n" + utf8_to_wide(SDL_GetError())).c_str(),
                        L"OveredV Setup - Startup Error", MB_OK | MB_ICONERROR);
#endif
            return 1;
        }
    }
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

    int init_w = kWinW;
    int init_h = kWinH;
    if (screenshot_path.empty()) {
        SDL_Rect usable{};
        if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.w > 0 && usable.h > 0) {
            /* Fill handheld / Steam Deck displays (1280x800) cleanly at >= 1.0x so text
             * stays large and sharp; keep desktop windows comfortably sized at <= 1.25x. */
            const bool compact_display = (usable.w <= 1366 || usable.h <= 840);
            const int pct = compact_display ? 96 : 86;
            const int max_w = (usable.w * pct) / 100;
            const int max_h = (usable.h * pct) / 100;
            const double scale = std::min(
                std::min(static_cast<double>(max_w) / kWinW, static_cast<double>(max_h) / kWinH),
                1.25);
            if (scale > 0.5) {
                init_w = static_cast<int>(std::round(kWinW * scale));
                init_h = static_cast<int>(std::round(kWinH * scale));
            }
        }
    }

    const Uint32 win_flags = screenshot_path.empty()
        ? (SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI)
        : SDL_WINDOW_HIDDEN;
    SDL_Window* win = SDL_CreateWindow(
        "OveredV - Armored Core V Setup",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        init_w, init_h, win_flags);
    if (!win) {
        std::fprintf(stderr, "overedv-setup: SDL_CreateWindow failed: %s\n", SDL_GetError());
#ifdef _WIN32
        MessageBoxW(nullptr, (L"Could not create setup window:\n" + utf8_to_wide(SDL_GetError())).c_str(),
                    L"OveredV Setup - Startup Error", MB_OK | MB_ICONERROR);
#endif
        SDL_Quit();
        return 1;
    }
    if (screenshot_path.empty()) {
        SDL_SetWindowMinimumSize(win, 760, 520);
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(
        win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        std::fprintf(stderr, "overedv-setup: SDL_CreateRenderer failed: %s\n", SDL_GetError());
#ifdef _WIN32
        MessageBoxW(nullptr, (L"Could not create setup renderer:\n" + utf8_to_wide(SDL_GetError())).c_str(),
                    L"OveredV Setup - Startup Error", MB_OK | MB_ICONERROR);
#endif
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_RenderSetLogicalSize(renderer, kWinW, kWinH);

    SdfFont font;
    if (!font.init(renderer)) {
        std::fprintf(stderr, "overedv-setup: SDF font init failed\n");
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    /* Headless visual verification mode (--screenshot <out.bmp> [--mock-state ...]) */
    if (!screenshot_path.empty()) {
        if (mock_state == "building") {
            app.mode = ViewMode::Building;
            app.step_index = 4;
            app.step_total = 7;
            app.step_name = "Compiling Game Module";
            app.step_detail = "176 translation units (14 parallel workers, FMA=ON)";
            app.progress_frac = 0.62;
            app.eta_s = 74.0;
            app.progress_label = "Compiled 109/176 (ppu_recomp_042.cpp)";
            app.logs.push_back("==> Preparing Game Files: BLUS30516 v01.03 verified");
            app.logs.push_back("==> Lifting PPU Code: 89,904 functions lifted");
            app.logs.push_back("==> Lifting SPU Programs: 24 images + 35 overlays + 1 JobChain");
            app.logs.push_back("==> Compiling Game Module: freestanding clang (-nostdlibinc)");
        } else if (mock_state == "done") {
            app.mode = ViewMode::Done;
            app.done_module = "~/.local/share/OveredV/overedv_game.so";
        } else if (mock_state == "error") {
            app.mode = ViewMode::Error;
            app.step_index = 0;
            app.step_name = "Preparing Game Files";
            app.error_msg = "RPCS3 did not produce decrypted output for: EBOOT.BIN, libsre.sprx, libspurs_jq.sprx";
            app.error_detail = "Command: flatpak run --filesystem=~/.local/share/OveredV/setup/unlock net.rpcs3.RPCS3 (exit 1)\n"
                               "qt.qpa.plugin: Could not find the Qt platform plugin \"offscreen\" in \"\"\n"
                               "Close RPCS3 if already open or check build.log for full details.";
            app.error_log_path = "~/.local/share/OveredV/setup/build.log";
            app.logs.push_back("==> Preparing Game Files: Preparing BLUS30516 game files, Update 01.03, and PS3 firmware...");
            app.logs.push_back("Verified Update 01.03 PKG SHA-256 (e1328184afd610a9...).");
            app.logs.push_back("Extracting UP0700-BLUS30516_00-ACVPATCH00000103-A0103-V0101-PE.pkg (10 files, native AES)...");
            app.logs.push_back("Installed Update 01.03 into ~/.local/share/OveredV/gamedata/dev_hdd0/game/BLUS30516.");
            app.logs.push_back("Running RPCS3 decrypt (headless) on 3 file(s)...");
            app.logs.push_back("ERROR: RPCS3 did not produce decrypted output for: EBOOT.BIN, libsre.sprx, libspurs_jq.sprx");
            app.logs.push_back("  qt.qpa.plugin: Could not find the Qt platform plugin \"offscreen\" in \"\"");
            app.error_scroll = 1000000;
        } else {
            auto argv_scan = app.base_builder_argv("--scan");
            app.run_builder_sync(argv_scan);
        }
        std::vector<HitBox> hits;
        render_frame(renderer, font, app, -1, -1, hits);
        SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, kWinW, kWinH, 32, SDL_PIXELFORMAT_ARGB8888);
        if (surf) {
            SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
            SDL_SaveBMP(surf, screenshot_path.c_str());
            SDL_FreeSurface(surf);
        }
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 0;
    }

    app.start_scan();

    int exit_code = 0;
    bool running = true;
    int mx = -1, my = -1;
    std::vector<HitBox> hits;
    int focus_idx = 0;
    bool focus_active = false;
    std::vector<SDL_GameController*> open_gcs;
    if (SDL_WasInit(SDL_INIT_GAMECONTROLLER) & SDL_INIT_GAMECONTROLLER) {
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            if (SDL_IsGameController(i)) {
                if (SDL_GameController* gc = SDL_GameControllerOpen(i)) {
                    open_gcs.push_back(gc);
                }
            }
        }
        if (!open_gcs.empty()) focus_active = true;
    }

    auto dispatch_action = [&](int act) {
        auto apply_pick = [&](const OsPickResult& pr, std::string& target) {
            if (!pr.backend_available) {
                std::lock_guard<std::mutex> lk(app.mtx);
                app.bootstrap_status =
                    "No file picker (zenity/kdialog) installed - drag & drop your game folder/ISO onto this window.";
            } else if (!pr.path.empty()) {
                {
                    std::lock_guard<std::mutex> lk(app.mtx);
                    target = pr.path;
                }
                app.start_scan();
            }
        };
        if (act == ACT_BROWSE_DISC) {
            apply_pick(pick_os_path(win, false, "Select Armored Core V Folder (contains PS3_GAME/)"),
                       app.override_disc);
        } else if (act == ACT_BROWSE_DISC_ISO) {
            apply_pick(pick_os_path(
                win, true,
                "Select Decrypted Armored Core V ISO (.iso / .dec.iso)",
                "PS3 Disc Images (*.iso *.ISO);;All Files (*)",
                "PS3 Disc Images (*.iso) | *.iso *.ISO",
                L"PS3 Disc Images (*.iso)\0*.iso\0All Files (*.*)\0*.*\0"),
                app.override_disc);
        } else if (act == ACT_BROWSE_EBOOT) {
            apply_pick(pick_os_path(
                win, true,
                "Select Update 01.03 .pkg, EBOOT.BIN, or decrypted EBOOT.elf",
                "PS3 Update / EBOOT (*.pkg *.PKG *.BIN *.bin *.elf *.ELF);;All Files (*)",
                "PS3 Update / EBOOT (*.pkg, EBOOT) | *.pkg *.PKG *.BIN *.bin *.elf *.ELF",
                L"PS3 Update / EBOOT (*.pkg;*.BIN;*.elf)\0*.pkg;*.BIN;*.elf\0All Files (*.*)\0*.*\0"),
                app.override_eboot);
        } else if (act == ACT_BROWSE_FW) {
            apply_pick(pick_os_path(win, false, "Select PS3 dev_flash Folder (contains libsre.sprx & libspurs_jq.sprx)"),
                       app.override_fw);
        } else if (act == ACT_BROWSE_RPCS3) {
            apply_pick(pick_os_path(
                win, true,
                "Select RPCS3 Emulator (rpcs3.AppImage / rpcs3 / rpcs3.exe)",
                "RPCS3 (*.AppImage *rpcs3*);;All Files (*)",
                "RPCS3 Executable | *.AppImage *rpcs3*",
                L"RPCS3 Executable (rpcs3.exe)\0*rpcs3*.exe;*.exe\0All Files (*.*)\0*.*\0"),
                app.override_rpcs3);
        } else if (act == ACT_TOGGLE_IMPORT_SAVE) {
            std::lock_guard<std::mutex> lk(app.mtx);
            app.import_save = !app.import_save;
        } else if (act == ACT_RESCAN) {
            app.start_scan();
        } else if (act == ACT_RESET_OVERRIDES) {
            {
                std::lock_guard<std::mutex> lk(app.mtx);
                app.override_disc.clear();
                app.override_eboot.clear();
                app.override_fw.clear();
                app.override_rpcs3.clear();
                app.bootstrap_status.clear();
            }
            app.start_scan();
        } else if (act == ACT_START_BUILD) {
            app.start_build();
        } else if (act == ACT_CANCEL_BUILD) {
            app.kill_child();
        } else if (act == ACT_BACK_TO_SETUP) {
            {
                std::lock_guard<std::mutex> lk(app.mtx);
                app.mode = ViewMode::Configure;
            }
            app.start_scan();
        } else if (act == ACT_COPY_ERROR) {
            std::string clip = app.build_clipboard_error_text();
            SDL_SetClipboardText(clip.c_str());
            std::lock_guard<std::mutex> lk(app.mtx);
            app.copied_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
        } else if (act == ACT_OPEN_LOG) {
            std::string lp;
            {
                std::lock_guard<std::mutex> lk(app.mtx);
                lp = app.error_log_path;
            }
            open_file_in_os(lp);
        } else if (act == ACT_SCROLL_UP) {
            std::lock_guard<std::mutex> lk(app.mtx);
            app.error_scroll = std::clamp(app.error_scroll - 4, 0, app.error_max_scroll);
        } else if (act == ACT_SCROLL_DOWN) {
            std::lock_guard<std::mutex> lk(app.mtx);
            app.error_scroll = std::clamp(app.error_scroll + 4, 0, app.error_max_scroll);
        } else if (act == ACT_LAUNCH) {
            exit_code = kExitLaunch;
            running = false;
        } else if (act == ACT_QUIT) {
            app.kill_child();
            running = false;
        }
    };

    auto move_focus = [&](int delta) {
        if (hits.empty()) { focus_idx = 0; return; }
        if (!focus_active) {
            focus_active = true;
            focus_idx = std::clamp(focus_idx, 0, static_cast<int>(hits.size()) - 1);
            return;
        }
        const int n = static_cast<int>(hits.size());
        focus_idx = (focus_idx + delta + n) % n;
    };

    int stick_latch_y = 0;
    int stick_latch_x = 0;
    Uint64 quit_arm_ms = 0;
    bool quit_hint_active = false;

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                app.kill_child();
                running = false;
            } else if (ev.type == SDL_CONTROLLERDEVICEADDED) {
                if (SDL_IsGameController(ev.cdevice.which)) {
                    if (SDL_GameController* gc = SDL_GameControllerOpen(ev.cdevice.which)) {
                        open_gcs.push_back(gc);
                        focus_active = true;
                    }
                }
            } else if (ev.type == SDL_CONTROLLERDEVICEREMOVED) {
                for (auto it = open_gcs.begin(); it != open_gcs.end(); ) {
                    SDL_Joystick* js = SDL_GameControllerGetJoystick(*it);
                    if (!js || SDL_JoystickInstanceID(js) == ev.cdevice.which) {
                        SDL_GameControllerClose(*it);
                        it = open_gcs.erase(it);
                    } else {
                        ++it;
                    }
                }
            } else if (ev.type == SDL_DROPFILE && ev.drop.file) {
                std::string dropped(ev.drop.file);
                SDL_free(ev.drop.file);
                ViewMode drop_mode;
                {
                    std::lock_guard<std::mutex> lk(app.mtx);
                    drop_mode = app.mode;
                }
                if (drop_mode == ViewMode::Configure && !app.worker_running.load()) {
                    namespace fs = std::filesystem;
                    std::error_code dec;
                    const fs::path dp = u8_path(dropped);
                    std::string low = dropped;
                    for (char& ch : low) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                    auto ends_with = [&](const char* suf) {
                        const size_t sl = std::strlen(suf);
                        return low.size() >= sl && low.compare(low.size() - sl, sl, suf) == 0;
                    };
                    bool accepted = false;
                    if (fs::is_directory(dp, dec)) {
                        std::lock_guard<std::mutex> lk(app.mtx);
                        if (fs::is_regular_file(dp / "PS3_GAME" / "PARAM.SFO", dec) ||
                            fs::is_regular_file(dp / "PARAM.SFO", dec)) {
                            app.override_disc = dropped;
                        } else if (fs::is_regular_file(dp / "sys" / "external" / "libsre.sprx", dec) ||
                                   fs::is_regular_file(dp / "sys" / "external" / "libsre.prx", dec) ||
                                   fs::is_regular_file(dp / "dev_flash" / "sys" / "external" / "libsre.sprx", dec) ||
                                   fs::is_regular_file(dp / "dev_flash" / "sys" / "external" / "libsre.prx", dec) ||
                                   fs::is_regular_file(dp / "libsre.sprx", dec) ||
                                   fs::is_regular_file(dp / "libsre.prx", dec)) {
                            app.override_fw = dropped;
                        } else {
                            app.override_disc = dropped;
                        }
                        accepted = true;
                    } else if (fs::is_regular_file(dp, dec)) {
                        std::lock_guard<std::mutex> lk(app.mtx);
                        if (ends_with(".pup")) {
                            app.bootstrap_status =
                                "PS3UPDAT.PUP is Sony-encrypted: install it once in RPCS3 (File -> Install Firmware), then point Firmware to dev_flash/.";
                        } else if (ends_with(".iso")) {
                            app.override_disc = dropped;
                            accepted = true;
                        } else if (ends_with(".pkg") || ends_with(".bin") || ends_with(".elf")) {
                            app.override_eboot = dropped;
                            accepted = true;
                        } else if (ends_with(".sprx") || ends_with(".prx")) {
                            app.override_fw = path_u8(dp.parent_path());
                            accepted = true;
                        } else if (low.find("rpcs3") != std::string::npos) {
                            app.override_rpcs3 = dropped;
                            accepted = true;
                        } else {
                            app.override_disc = dropped;
                            accepted = true;
                        }
                    }
                    if (accepted) app.start_scan();
                }
            } else if (ev.type == SDL_MOUSEMOTION) {
                if (std::abs(ev.motion.x - mx) >= 2 || std::abs(ev.motion.y - my) >= 2) {
                    focus_active = false;
                }
                mx = ev.motion.x;
                my = ev.motion.y;
            } else if (ev.type == SDL_MOUSEWHEEL) {
                std::lock_guard<std::mutex> lk(app.mtx);
                if (app.mode == ViewMode::Error) {
                    app.error_scroll = std::clamp(app.error_scroll - ev.wheel.y * 3, 0, app.error_max_scroll);
                }
            } else if (ev.type == SDL_CONTROLLERAXISMOTION) {
                if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
                    int dir = (ev.caxis.value < -16000) ? -1 : (ev.caxis.value > 16000 ? 1 : 0);
                    if (dir != 0 && dir != stick_latch_y) move_focus(dir);
                    stick_latch_y = dir;
                } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
                    int dir = (ev.caxis.value < -16000) ? -1 : (ev.caxis.value > 16000 ? 1 : 0);
                    if (dir != 0 && dir != stick_latch_x) move_focus(dir);
                    stick_latch_x = dir;
                }
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                const Uint8 b = ev.cbutton.button;
                if (b == SDL_CONTROLLER_BUTTON_DPAD_UP || b == SDL_CONTROLLER_BUTTON_DPAD_LEFT) {
                    move_focus(-1);
                } else if (b == SDL_CONTROLLER_BUTTON_DPAD_DOWN || b == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
                    move_focus(+1);
                } else if (b == SDL_CONTROLLER_BUTTON_A || b == SDL_CONTROLLER_BUTTON_START) {
                    if (!hits.empty()) {
                        focus_active = true;
                        focus_idx = std::clamp(focus_idx, 0, static_cast<int>(hits.size()) - 1);
                        dispatch_action(hits[static_cast<size_t>(focus_idx)].action);
                    }
                } else if (b == SDL_CONTROLLER_BUTTON_B) {
                    std::lock_guard<std::mutex> lk(app.mtx);
                    if (app.mode == ViewMode::Configure) {
                        const Uint64 now = SDL_GetTicks64();
                        if (now <= quit_arm_ms) {
                            running = false;
                        } else {
                            quit_arm_ms = now + 3500u;
                            quit_hint_active = true;
                            app.bootstrap_status = "Press B again within 3s to exit Setup.";
                        }
                    } else if (app.mode != ViewMode::Building) {
                        running = false;
                    }
                }
            } else if (ev.type == SDL_KEYDOWN &&
                       (ev.key.keysym.sym == SDLK_F11 ||
                        (ev.key.keysym.sym == SDLK_RETURN && (ev.key.keysym.mod & KMOD_ALT)))) {
                const Uint32 fl = SDL_GetWindowFlags(win);
                if (fl & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(win);
                else SDL_MaximizeWindow(win);
            } else if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE && ev.key.repeat == 0) {
                std::lock_guard<std::mutex> lk(app.mtx);
                if (app.mode == ViewMode::Configure) {
                    const Uint64 now = SDL_GetTicks64();
                    if (now <= quit_arm_ms) {
                        running = false;
                    } else {
                        quit_arm_ms = now + 3500u;
                        quit_hint_active = true;
                        app.bootstrap_status = "Press Esc again within 3s to exit Setup.";
                    }
                } else if (app.mode != ViewMode::Building) {
                    running = false;
                }
            } else if (ev.type == SDL_KEYDOWN &&
                       (ev.key.keysym.sym == SDLK_TAB ||
                        ev.key.keysym.sym == SDLK_UP || ev.key.keysym.sym == SDLK_DOWN ||
                        ev.key.keysym.sym == SDLK_LEFT || ev.key.keysym.sym == SDLK_RIGHT ||
                        ev.key.keysym.sym == SDLK_PAGEUP || ev.key.keysym.sym == SDLK_PAGEDOWN ||
                        ev.key.keysym.sym == SDLK_RETURN || ev.key.keysym.sym == SDLK_SPACE)) {
                ViewMode cur_mode;
                {
                    std::lock_guard<std::mutex> lk(app.mtx);
                    cur_mode = app.mode;
                }
                const SDL_Keycode sym = ev.key.keysym.sym;
                if (cur_mode == ViewMode::Error &&
                    (sym == SDLK_UP || sym == SDLK_DOWN || sym == SDLK_PAGEUP || sym == SDLK_PAGEDOWN)) {
                    std::lock_guard<std::mutex> lk(app.mtx);
                    int delta = (sym == SDLK_UP) ? -2 : (sym == SDLK_DOWN) ? 2 : (sym == SDLK_PAGEUP) ? -8 : 8;
                    app.error_scroll = std::clamp(app.error_scroll + delta, 0, app.error_max_scroll);
                } else if (sym == SDLK_TAB) {
                    move_focus((ev.key.keysym.mod & KMOD_SHIFT) ? -1 : +1);
                } else if (sym == SDLK_UP || sym == SDLK_LEFT) {
                    move_focus(-1);
                } else if (sym == SDLK_DOWN || sym == SDLK_RIGHT) {
                    move_focus(+1);
                } else if ((sym == SDLK_RETURN || sym == SDLK_SPACE) && ev.key.repeat == 0) {
                    if (!hits.empty()) {
                        focus_active = true;
                        focus_idx = std::clamp(focus_idx, 0, static_cast<int>(hits.size()) - 1);
                        dispatch_action(hits[static_cast<size_t>(focus_idx)].action);
                    }
                }
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                focus_active = false;
                mx = ev.button.x;
                my = ev.button.y;
                int act = ACT_NONE;
                for (const auto& hb : hits) {
                    if (mx >= hb.x && mx < hb.x + hb.w && my >= hb.y && my < hb.y + hb.h) {
                        act = hb.action;
                        break;
                    }
                }
                if (act != ACT_NONE) dispatch_action(act);
            }
        }

        if (quit_hint_active && SDL_GetTicks64() > quit_arm_ms) {
            quit_hint_active = false;
            std::lock_guard<std::mutex> lk(app.mtx);
            if (app.bootstrap_status == "Press B again within 3s to exit Setup." ||
                app.bootstrap_status == "Press Esc again within 3s to exit Setup.") {
                app.bootstrap_status.clear();
            }
        }
        if (!hits.empty() && focus_idx >= static_cast<int>(hits.size())) {
            focus_idx = static_cast<int>(hits.size()) - 1;
        }
        render_frame(renderer, font, app, mx, my, hits, focus_active ? focus_idx : -1);
        SDL_Delay(16);
    }

    for (SDL_GameController* gc : open_gcs) {
        SDL_GameControllerClose(gc);
    }
    open_gcs.clear();

    app.shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(win);
    SDL_Quit();
#ifdef _WIN32
    if (exit_code == kExitLaunch) {
        if (!has_win_host) {
            MessageBoxW(nullptr,
                (L"Could not find bin\\OveredV-Host.exe beside OveredV.exe.\n\n"
                 L"Make sure you extracted the entire OveredV-win64.zip folder before launching."),
                L"OveredV - Missing Host Binary", MB_OK | MB_ICONERROR);
            return 1;
        }
        std::map<std::string, std::string> env_map;
        const std::filesystem::path dd(utf8_to_wide(app.data_dir));
        if (win_game_ready(dd, env_map)) {
            const std::filesystem::path cached_py = dd / "tools" / "python" / "python.exe";
            std::string py_use = std::filesystem::is_regular_file(cached_py, win_ec)
                ? wide_to_utf8(cached_py.wstring()) : app.python_bin;
            return win_launch_host(win_host_exe, dd, std::filesystem::path(utf8_to_wide(app.src_root)),
                                   py_use, env_map, game_args);
        }
        MessageBoxW(nullptr,
            L"Game build files could not be verified after setup.\n\n"
            L"Run OveredV.exe --setup to inspect or rebuild your local game module.",
            L"OveredV - Incomplete Setup", MB_OK | MB_ICONERROR);
        return 1;
    }
#endif
    return exit_code;
}

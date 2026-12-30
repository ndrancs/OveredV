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
#include "acv_cjk_font.h"
#include "acv_i18n.h"
#include "acv_config.h"
#include "acv_maintenance.h"
#include "acv_update_archive.h"
#include "acv_setup_engine.h"
#include "overedv_version.h"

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
        if (cjk_tex_) SDL_DestroyTexture(cjk_tex_);
        if (tex_) SDL_DestroyTexture(tex_);
    }

    static int glyph_index_for_cp(uint32_t cp)
    {
        if (cp >= static_cast<uint32_t>(ACV_FONT_FIRST) &&
            cp < static_cast<uint32_t>(ACV_FONT_FIRST + ACV_FONT_COUNT)) {
            return static_cast<int>(cp) - ACV_FONT_FIRST;
        }
        if (cp >= 0x80u) {
            return static_cast<int>('?') - ACV_FONT_FIRST;
        }
        return 0;
    }

    float codepoint_advance(uint32_t cp, float scale) const
    {
        if (cp < 0x80u) {
            const int idx = glyph_index_for_cp(cp);
            return (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * scale;
        }
        AcvCjkGlyph gl{};
        if (acv_cjk_get_glyph(cp, &gl)) {
            return gl.adv16 * scale;
        }
        const int idx = glyph_index_for_cp('?');
        return (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * scale;
    }

    float measure(const char* text, float scale, bool raw = false) const
    {
        if (!text || scale <= 0.0f) return 0.0f;
        if (!raw) text = acv::i18n_ui(text);
        float w = 0.0f;
        const char* p = text;
        while (*p) {
            const uint32_t cp = acv_utf8_next(&p);
            w += codepoint_advance(cp, scale);
        }
        return w;
    }

    /* Word-wrap text into crisp lines that never shrink below `scale`, preserving '\n'
     * and respecting CJK Kinsoku break rules (#47). */
    std::vector<std::string> wrap(const std::string& text, float scale, float max_w) const
    {
        const std::string loc(acv::i18n_ui(text.c_str()));
        return acv::utf8_wrap_lines(
            loc, scale, max_w,
            [this](const char* s, float sc) { return this->measure(s, sc, true); });
    }

    /* Draw single line, gently scaling down at most to 82% then truncating cleanly on UTF-8 boundary with "...". */
    void draw_clipped(float x, float y, float scale, uint32_t rgba, const std::string& text, float max_w) const
    {
        if (text.empty()) return;
        std::string flat(acv::i18n_ui(text.c_str()));
        for (char& c : flat) {
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        }
        const float mw = measure(flat.c_str(), scale, true);
        if (max_w <= 0.0f || mw <= max_w) {
            draw(x, y, scale, rgba, flat.c_str(), 0.0f, true);
            return;
        }
        const float min_scale = scale * 0.82f;
        if (measure(flat.c_str(), min_scale, true) <= max_w) {
            draw(x, y, scale, rgba, flat.c_str(), max_w, true);
            return;
        }
        const std::string trimmed = acv::utf8_clip_ellipsis(
            flat, min_scale, max_w,
            [this](const char* s, float sc) { return this->measure(s, sc, true); });
        draw(x, y, min_scale, rgba, trimmed.c_str(), 0.0f, true);
    }

    void sync_cjk_tex() const
    {
        if (!renderer_) return;
        const uint32_t ver = acv_cjk_version();
        if (ver == 0u || (cjk_tex_ && cjk_uploaded_ver_ == ver)) return;
        const uint8_t* pixels = acv_cjk_pixels();
        if (!pixels) return;

        bool first_upload = false;
        if (!cjk_tex_) {
            cjk_tex_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888,
                                         SDL_TEXTUREACCESS_STREAMING,
                                         ACV_CJK_TEX_W, ACV_CJK_TEX_H);
            if (!cjk_tex_) return;
            SDL_SetTextureBlendMode(cjk_tex_, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(cjk_tex_, SDL_ScaleModeLinear);
            first_upload = true;
        }

        const int stride = ACV_CJK_TEX_W * 4;
        if (first_upload || cjk_uploaded_ver_ == 0u) {
            SDL_UpdateTexture(cjk_tex_, nullptr, pixels, stride);
        } else {
            /* Coalesce contiguous dirty 32px cell-rows for hitch-free partial streaming. */
            int r = 0;
            while (r < ACV_CJK_ROWS) {
                if (acv_cjk_row_version(r) <= cjk_uploaded_ver_) {
                    ++r;
                    continue;
                }
                const int r0 = r;
                while (r < ACV_CJK_ROWS && acv_cjk_row_version(r) > cjk_uploaded_ver_) ++r;
                SDL_Rect band{ 0, r0 * ACV_CJK_CELL, ACV_CJK_TEX_W, (r - r0) * ACV_CJK_CELL };
                SDL_UpdateTexture(cjk_tex_, &band,
                                  pixels + static_cast<size_t>(band.y) * static_cast<size_t>(stride),
                                  stride);
            }
        }
        cjk_uploaded_ver_ = ver;
    }

    void draw(float x, float y, float scale, uint32_t rgba, const char* text,
              float max_w = 0.0f, bool raw = false) const
    {
        if (!tex_ || !text || !*text) return;
        if (!raw) text = acv::i18n_ui(text);
        float eff_scale = scale;
        if (max_w > 0.0f) {
            const float mw = measure(text, scale, true);
            if (mw > max_w && mw > 1.0f) {
                eff_scale = scale * (max_w / mw);
            }
        }
        const Uint8 cr = static_cast<Uint8>((rgba >> 24) & 0xFFu);
        const Uint8 cg = static_cast<Uint8>((rgba >> 16) & 0xFFu);
        const Uint8 cb = static_cast<Uint8>((rgba >> 8) & 0xFFu);
        const Uint8 ca = static_cast<Uint8>(rgba & 0xFFu);
        SDL_SetTextureColorMod(tex_, cr, cg, cb);
        SDL_SetTextureAlphaMod(tex_, ca);

        bool has_cjk = false;
        for (const char* scan = text; *scan;) {
            const uint32_t scp = acv_utf8_next(&scan);
            if (scp >= 0x80u) {
                has_cjk = true;
                AcvCjkGlyph dummy{};
                (void)acv_cjk_get_glyph(scp, &dummy);
            }
        }
        if (has_cjk) {
            sync_cjk_tex();
            if (cjk_tex_) {
                SDL_SetTextureColorMod(cjk_tex_, cr, cg, cb);
                SDL_SetTextureAlphaMod(cjk_tex_, ca);
            }
        }

        const float cell_px = (static_cast<float>(ACV_FONT_CELL_W) / 24.0f) * 16.0f * eff_scale;
        const float pad_px  = (static_cast<float>(ACV_FONT_PAD) / 24.0f) * 16.0f * eff_scale;
        float pen_x = x;
        const char* p = text;
        while (*p) {
            const uint32_t cp = acv_utf8_next(&p);
            if (cp < 0x80u) {
                const int idx = glyph_index_for_cp(cp);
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
            } else {
                AcvCjkGlyph gl{};
                if (cjk_tex_ && acv_cjk_get_glyph(cp, &gl)) {
                    const float w_px = gl.draw_w16 * eff_scale;
                    const float h_px = gl.draw_h16 * eff_scale;
                    const float xoff = gl.xoff16 * eff_scale;
                    const float yoff = (h_px - 17.0f * eff_scale) * 0.5f;
                    SDL_Rect src{
                        (gl.slot % ACV_CJK_COLS) * ACV_CJK_CELL,
                        (gl.slot / ACV_CJK_COLS) * ACV_CJK_CELL,
                        ACV_CJK_CELL,
                        ACV_CJK_CELL
                    };
                    SDL_Rect dst{
                        static_cast<int>(std::round(pen_x - xoff)),
                        static_cast<int>(std::round(y - yoff)),
                        static_cast<int>(std::round(w_px)),
                        static_cast<int>(std::round(h_px))
                    };
                    SDL_RenderCopy(renderer_, cjk_tex_, &src, &dst);
                    pen_x += gl.adv16 * eff_scale;
                } else {
                    const int idx = glyph_index_for_cp('?');
                    pen_x += (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * eff_scale;
                }
            }
        }
    }

private:
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* tex_ = nullptr;
    mutable SDL_Texture* cjk_tex_ = nullptr;
    mutable uint32_t cjk_uploaded_ver_ = 0;
};


using namespace acv::setup;

OsPickResult pick_os_path(SDL_Window* owner_win, bool pick_file, const std::string& title,
                          const std::string& filter_kdialog = "",
                          const std::string& filter_zenity = "",
                          const wchar_t* filter_win = nullptr)
{
    void* native_hwnd = nullptr;
#ifdef _WIN32
    if (owner_win) {
        SDL_SysWMinfo wm{};
        SDL_VERSION(&wm.version);
        if (SDL_GetWindowWMInfo(owner_win, &wm)) {
            native_hwnd = static_cast<void*>(wm.info.win.window);
        }
    }
#else
    (void)owner_win;
#endif
    return acv::setup::pick_os_path_native(native_hwnd, pick_file, title,
                                           filter_kdialog, filter_zenity, filter_win);
}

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
    ACT_CHANGE_DATA_DIR,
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
    ACT_TOGGLE_UI_LANG,
    ACT_QUIT,
};

static void load_setup_ui_language(const std::string& data_dir)
{
    if (const char* env_l = std::getenv("OVEREDV_UI_LANG"); env_l && env_l[0]) {
        acv::i18n_set_locale_code(env_l);
        return;
    }
    if (data_dir.empty()) return;
    std::error_code ec;
    const auto ini_p = acv::setup::u8_path(data_dir) / "gamedata" / "acv_launcher.ini";
    if (!std::filesystem::is_regular_file(ini_p, ec)) return;
    std::ifstream in(ini_p);
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = acv::maint::detail::trim_ws(line.substr(0, eq));
        if (k == "ui_language") {
            std::string v = acv::maint::detail::trim_ws(line.substr(eq + 1));
            acv::i18n_set_locale_code(v.c_str());
            break;
        }
    }
}

static void save_setup_ui_language(const std::string& data_dir, acv::UiLocale loc)
{
    const char* code = acv::ui_locale_code(loc);
    SDL_setenv("OVEREDV_UI_LANG", code, 1);
    if (data_dir.empty()) return;
    std::error_code ec;
    const auto gd_dir = acv::setup::u8_path(data_dir) / "gamedata";
    std::filesystem::create_directories(gd_dir, ec);
    const auto ini_p = gd_dir / "acv_launcher.ini";
    std::vector<std::string> lines;
    bool updated = false;
    if (std::filesystem::is_regular_file(ini_p, ec)) {
        std::ifstream in(ini_p);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto eq = line.find('=');
            if (eq != std::string::npos && acv::maint::detail::trim_ws(line.substr(0, eq)) == "ui_language") {
                lines.push_back(std::string("ui_language=") + code);
                updated = true;
            } else {
                lines.push_back(std::move(line));
            }
        }
    }
    if (!updated) {
        lines.push_back(std::string("ui_language=") + code);
    }
    std::ofstream out(ini_p, std::ios::binary | std::ios::trunc);
    for (const auto& l : lines) out << l << "\n";
}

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
              "Armored Core V (BLUS30516) & Verdict Day (BLUS31194)  |  Clean-room local build");
    {
        const float vw = font.measure(OVEREDV_VERSION_STR, 0.88f, true);
        const int pw = static_cast<int>(std::ceil(vw)) + 20;
        const int px = kWinW - 40 - pw;
        fill_rect(r, px, 43, pw, 26, 0x070B10FFu);
        draw_border(r, px, 43, pw, 26, kColCyanDim);
        font.draw(static_cast<float>(px + 10), 49.0f, 0.88f, kColCyan, OVEREDV_VERSION_STR, 0.0f, true);
        const char* lang_lbl = (acv::i18n_locale() == acv::UiLocale::ZhCn) ? "LANG: 中文" : "LANG: EN";
        add_button(px - 116, 43, 108, 26, lang_lbl, ACT_TOGGLE_UI_LANG, 0, true);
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
        const auto dspace = acv::maint::query_disk_space(app.data_dir);
        std::string dd = (env_u8("OVEREDV_PORTABLE_FALLBACK") == "1" ? "Portable folder read-only; using: " : "Data folder: ") + app.data_dir;
        if (dspace.ok) dd += " (" + acv::maint::format_bytes_human(dspace.available_bytes) + " free)";
        font.draw_clipped(380, static_cast<float>(oy + 13), 0.81f, kColTextDim, dd, static_cast<float>(kWinW - 562));
        add_button(kWinW - 172, oy + 7, 124, 24, "CHANGE FOLDER", ACT_CHANGE_DATA_DIR, 0, !busy);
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
            add_button(kWinW - 254, by, 218, 48, "LAUNCH OVEREDV", ACT_LAUNCH, 1, !busy && app.scan.disc_ok);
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
                    std::map<std::string, std::string>& env_out,
                    bool is_acvd = false)
{
    namespace fs = std::filesystem;
    const fs::path title_dir = is_acvd ? (data_dir / "acvd") : data_dir;
    const fs::path gd = title_dir / "gamedata";
    const char* env_name = is_acvd ? "acvd_paths.env" : "acv_paths.env";
    const char* mod_name = is_acvd ? "overedvd_game.dll" : "overedv_game.dll";
    const char* exp_tid  = is_acvd ? "BLUS31194" : "BLUS30516";
    env_out = parse_acv_env_win(gd / env_name);
    std::error_code ec;
    auto pick = [&](const char* key, const fs::path& fallback) -> std::string {
        auto it = env_out.find(key);
        if (it != env_out.end() && !it->second.empty() &&
            fs::is_regular_file(utf8_to_wide(it->second), ec)) {
            return it->second;
        }
        return wide_to_utf8(fallback.wstring());
    };
    std::string mod   = pick("PS3_GAME_MODULE", title_dir / mod_name);
    std::string eboot = pick("ACV_EBOOT", title_dir / "work" / "game" / "EBOOT.elf");
    std::string sre   = pick("PS3_LIBSRE_IMAGE", title_dir / "work" / "libsre" / "libsre_image.bin");
    std::string jq    = pick("PS3_LIBSPURS_JQ_IMAGE", title_dir / "work" / "libspurs_jq" / "libspurs_jq_image.bin");
    std::string vfs   = env_out.count("PS3_VFS_ROOT") ? env_out["PS3_VFS_ROOT"] : "";
    if ((vfs.empty() || !fs::is_directory(fs::path(utf8_to_wide(vfs)) / "PS3_GAME", ec)) &&
        fs::is_directory(gd / "PS3_GAME", ec)) {
        vfs = wide_to_utf8(gd.wstring());
    }
    if (!fs::is_regular_file(utf8_to_wide(mod), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(eboot), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(sre), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(jq), ec)) return false;
    if (vfs.empty() || !fs::is_directory(fs::path(utf8_to_wide(vfs)) / "PS3_GAME", ec)) return false;
    /* If built by Setup Wizard, ensure manifest matches current ABI, SPU schema & title ID. */
    const fs::path mf_path = fs::path(utf8_to_wide(mod)).parent_path() / "build_manifest.json";
    if (fs::is_regular_file(mf_path, ec)) {
        std::ifstream mf_in(mf_path, std::ios::binary);
        if (!mf_in) return false;
        std::string mf_txt((std::istreambuf_iterator<char>(mf_in)), std::istreambuf_iterator<char>());
        constexpr int kExpectedSplitAbi  = 4;
        constexpr int kExpectedSpuSchema = 6;
        if (static_cast<int>(json_get_number(mf_txt, "abi", 0.0)) != kExpectedSplitAbi ||
            static_cast<int>(json_get_number(mf_txt, "spu_schema", 0.0)) != kExpectedSpuSchema) {
            return false;
        }
        const std::string mf_tid = json_get_string(mf_txt, "title_id");
        if (!mf_tid.empty() && mf_tid != exp_tid) {
            return false;
        }
    }
    env_out["PS3_GAME_MODULE"] = mod;
    env_out["ACV_EBOOT"] = eboot;
    env_out["PS3_LIBSRE_IMAGE"] = sre;
    env_out["PS3_LIBSPURS_JQ_IMAGE"] = jq;
    env_out["PS3_VFS_ROOT"] = vfs;
    if (is_acvd) {
        env_out["OVERED_TITLE"] = "acvd";
        env_out["PS3_HDD0_ROOT"] = wide_to_utf8((gd / "dev_hdd0").wstring());
        env_out["PS3_HDD1_ROOT"] = wide_to_utf8((gd / "dev_hdd1").wstring());
        env_out["PS3_SAVEDATA_ROOT"] = wide_to_utf8((gd / "savedata").wstring());
        env_out["PS3_SHADER_CACHE"] = wide_to_utf8((title_dir / "shader_cache").wstring());
        env_out["SPURS_ROUND_NOTIFY_SKIP"] = "48859180,01E28F80,01E29000,01E29080";
        env_out["PS3_TITLE"] = "OveredV - Armored Core: Verdict Day [ALPHA]";
    }
    return true;
}

enum class WinUpdateResult { NoOp, Applied, FailedPreserved, FailedCorrupt };

// Setup owns replacement because the game host has already exited. Keep a
// rollback copy of every existing binary until the entire copy phase commits.
static bool is_name_surrogate_reparse(const std::filesystem::path &p)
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
}

WinUpdateResult win_apply_pending_update(const std::filesystem::path &data_dir, const std::filesystem::path &exe_dir)
{
    namespace fs = std::filesystem;
    const fs::path stage = data_dir / L"update_stage", pending = stage / L"update.pending";
    // Image renames must stay on the installation volume, even when data is
    // stored on a different drive (e.g. LOCALAPPDATA versus a games drive).
    const fs::path backup = exe_dir / L"OveredV.update.rollback";
    const fs::path old_exe = exe_dir / L"OveredV.exe.old";
    auto safe_ancestors = [&](fs::path p)
    {
        while (!p.empty() && p != p.root_path())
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
        bool heal_ok = true;
        std::error_code rec_ec;
        for (fs::recursive_directory_iterator it(backup, rec_ec), end; !rec_ec && it != end; it.increment(rec_ec)) {
            std::error_code item_ec;
            if (it->is_regular_file(item_ec) && !item_ec) {
                const fs::path rel = it->path().lexically_relative(backup);
                const fs::path dst = exe_dir / rel;
                fs::create_directories(dst.parent_path(), item_ec);
                item_ec.clear();
                if (fs::exists(dst, item_ec)) {
                    item_ec.clear();
                    fs::remove(dst, item_ec);
                }
                item_ec.clear();
                fs::rename(it->path(), dst, item_ec);
                if (item_ec) heal_ok = false;
            }
        }
        if (rec_ec) heal_ok = false;
        std::error_code exe_ec;
        if (!is_name_surrogate_reparse(old_exe) && fs::is_regular_file(old_exe, exe_ec) &&
            !fs::exists(exe_dir / L"OveredV.exe", exe_ec))
        {
            exe_ec.clear();
            fs::rename(old_exe, exe_dir / L"OveredV.exe", exe_ec);
            if (exe_ec) heal_ok = false;
        }
        if (heal_ok) {
            std::error_code rm_ec;
            fs::remove_all(backup, rm_ec);
        }
    }
    cleanup_committed_backup();
    if (!is_name_surrogate_reparse(old_exe) &&
        (!fs::exists(backup, ec) || fs::exists(backup / L"update.applied", ec)))
        fs::remove(old_exe, ec);
    const fs::path old_sdl = exe_dir / L"SDL2.dll.old";
    if (!is_name_surrogate_reparse(old_sdl) &&
        (!fs::exists(backup, ec) || fs::exists(backup / L"update.applied", ec)))
        fs::remove(old_sdl, ec);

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
        std::map<std::string, std::string> fields;
        bool reached_eof = false;
        {
            std::ifstream f(pending, std::ios::binary);
            std::string line;
            while (std::getline(f, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                const size_t eq = line.find('=');
                if (eq == std::string::npos || !fields.emplace(line.substr(0, eq), line.substr(eq + 1)).second)
                {
                    f.close();
                    return fail(L"Malformed update metadata.");
                }
            }
            reached_eof = f.eof();
        }
        const std::string sha = fields["sha256"];
        if (!reached_eof || fields.size() != 3 || fields["tag"].empty() || fields["zip"] != "OveredV-win64.zip" ||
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
        auto run_extract_tool = [&](const fs::path &exe, const std::wstring &cmdline) -> DWORD
        {
            std::vector<wchar_t> args(cmdline.begin(), cmdline.end());
            args.push_back(0);
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                nullptr, nullptr, &si, &pi))
                return static_cast<DWORD>(-1);
            const DWORD waited = WaitForSingleObject(pi.hProcess, 60000);
            DWORD rc = 1;
            if (waited == WAIT_OBJECT_0)
                GetExitCodeProcess(pi.hProcess, &rc);
            else
            {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 5000);
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return rc;
        };
        auto ps_single_quote = [](const std::wstring &s) -> std::wstring
        {
            // PowerShell 5.1 treats ASCII ' (U+0027) AND Unicode curly single quotes
            // (U+2018..U+201B) as single-quote string delimiters — double all five.
            std::wstring out = L"'";
            for (wchar_t c : s)
            {
                if (c == L'\'' || c == 0x2018 || c == 0x2019 || c == 0x201A || c == 0x201B) {
                    out.push_back(c);
                    out.push_back(c);
                } else {
                    out.push_back(c);
                }
            }
            out.push_back(L'\'');
            return out;
        };
        std::string inproc_err;
        DWORD result = acv::update_archive_extract_verified(zip, unpacked, &inproc_err)
                           ? 0u
                           : static_cast<DWORD>(-1);
        if (result == static_cast<DWORD>(-1))
        {
            fs::remove_all(unpacked, ec);
            ec.clear();
            fs::create_directory(unpacked);
            const fs::path tar = win_sys32_tool(L"tar.exe");
            if (!tar.empty() && fs::is_regular_file(tar, ec))
            {
                const std::wstring cmd = quote_win_arg_w(tar.wstring()) + L" -xf " +
                                         quote_win_arg_w(zip.wstring()) + L" -C " +
                                         quote_win_arg_w(unpacked.wstring());
                result = run_extract_tool(tar, cmd);
            }
        }
        if (result == static_cast<DWORD>(-1))
        {
            // Fallback for pre-1803 Windows 10 where System32\tar.exe is absent.
            const fs::path ps = win_sys32_tool(L"WindowsPowerShell\\v1.0\\powershell.exe");
            if (ps.empty() || !fs::is_regular_file(ps, ec))
                return fail(L"Neither Windows tar.exe nor PowerShell was found.");
            const std::wstring ps_script =
                L"Expand-Archive -LiteralPath " + ps_single_quote(zip.wstring()) +
                L" -DestinationPath " + ps_single_quote(unpacked.wstring()) + L" -Force";
            const std::wstring ps_cmd = quote_win_arg_w(ps.wstring()) +
                                        L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command " +
                                        quote_win_arg_w(ps_script);
            result = run_extract_tool(ps, ps_cmd);
            if (result == static_cast<DWORD>(-1))
                return fail(L"Could not start Windows PowerShell for ZIP extraction.");
        }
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
        // Commit BEFORE removing update.pending or copying rollback archive:
        // write update.applied first so a crash/kill in the rollback copy window
        // never tricks next-launch self-heal into restoring old DLLs over new OveredV.exe.
        {
            std::ofstream applied(backup / L"update.applied", std::ios::binary | std::ios::trunc);
            applied << "applied\n";
            applied.flush();
            if (!applied)
                return fail(L"Could not write update commit marker.");
        }
        installed.clear();
        backed.clear();
        ec.clear();
        fs::remove(pending, ec);
        {
            const fs::path prev_rb = exe_dir / L"OveredV.rollback";
            std::error_code rbec;
            if (!is_name_surrogate_reparse(prev_rb)) {
                fs::remove_all(prev_rb, rbec);
                rbec.clear();
                fs::create_directories(prev_rb, rbec);
                if (!rbec) {
                    for (fs::recursive_directory_iterator it(backup, rbec), end; !rbec && it != end; it.increment(rbec)) {
                        std::error_code iec;
                        if (is_name_surrogate_reparse(it->path())) {
                            it.disable_recursion_pending();
                            continue;
                        }
                        if (it->is_regular_file(iec) && !iec) {
                            const fs::path rel = it->path().lexically_relative(backup);
                            if (rel.filename() == L"update.applied") continue;
                            const fs::path dst = prev_rb / rel;
                            fs::create_directories(dst.parent_path(), iec);
                            iec.clear();
                            fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, iec);
                        }
                    }
                    if (!is_name_surrogate_reparse(old_exe) && fs::is_regular_file(old_exe, rbec)) {
                        fs::copy_file(old_exe, prev_rb / L"OveredV.exe", fs::copy_options::overwrite_existing, rbec);
                    }
                    {
                        std::ofstream meta(prev_rb / L"rollback_meta.txt", std::ios::binary | std::ios::trunc);
                        if (meta) {
                            const auto tag_it = fields.find("tag");
                            meta << "replaced_by=" << (tag_it != fields.end() ? tag_it->second : "unknown") << "\n";
                        }
                    }
                }
            }
        }
        cleanup_committed_backup();
        ec.clear(); fs::remove_all(stage, ec);
        return WinUpdateResult::Applied;
    }
    catch (const std::exception &)
    {
        return fail(L"Update could not be applied (file access or disk error).");
    }
}

bool win_apply_pending_rollback(const std::filesystem::path &data_dir,
                                const std::filesystem::path &exe_dir,
                                bool cli_requested)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path req = data_dir / L"update_stage" / L"rollback.requested";
    const bool has_req = fs::is_regular_file(req, ec) && !is_name_surrogate_reparse(req);
    if (!cli_requested && !has_req) return false;
    fs::remove(req, ec);

    const fs::path rb = exe_dir / L"OveredV.rollback";
    if (!fs::is_directory(rb, ec) || is_name_surrogate_reparse(rb)) {
        MessageBoxW(nullptr, L"No previous version backup (OveredV.rollback) was found.",
                    L"OveredV Rollback", MB_OK | MB_ICONWARNING);
        return false;
    }
    // Collect all files inside OveredV.rollback first and reject reparse points/escapes.
    std::vector<fs::path> rel_files;
    for (fs::recursive_directory_iterator it(rb, ec), end; !ec && it != end; it.increment(ec)) {
        if (is_name_surrogate_reparse(it->path())) {
            MessageBoxW(nullptr, L"Refusing rollback: symbolic link or reparse point inside OveredV.rollback.",
                        L"OveredV Rollback Failed", MB_OK | MB_ICONERROR);
            return false;
        }
        std::error_code iec;
        if (!it->is_regular_file(iec) || iec) continue;
        const fs::path rel = it->path().lexically_relative(rb);
        if (rel.empty() || rel.is_absolute() || rel.filename() == L"rollback_meta.txt") continue;
        bool bad = false;
        for (const auto &part : rel) {
            if (part == L".." || part == L".") { bad = true; break; }
        }
        if (bad) return false;
        rel_files.push_back(rel);
    }
    if (ec || rel_files.empty()) {
        MessageBoxW(nullptr, L"OveredV.rollback backup is empty or unreadable.",
                    L"OveredV Rollback Failed", MB_OK | MB_ICONERROR);
        return false;
    }

    // Transactional restore: rename loaded binaries (including OveredV.exe and SDL2.dll)
    // to .rb_old before copying, and undo everything if any single file fails.
    std::vector<std::pair<fs::path, fs::path>> moved_aside;
    std::vector<fs::path> newly_created;
    auto undo_all = [&]() {
        std::error_code uec;
        for (auto it = newly_created.rbegin(); it != newly_created.rend(); ++it) {
            fs::remove(*it, uec);
            uec.clear();
        }
        for (auto it = moved_aside.rbegin(); it != moved_aside.rend(); ++it) {
            fs::remove(it->first, uec);
            uec.clear();
            fs::rename(it->second, it->first, uec);
            uec.clear();
        }
    };

    bool all_ok = true;
    for (const auto &rel : rel_files) {
        const fs::path src = rb / rel;
        const fs::path dst = exe_dir / rel;
        std::error_code iec;
        if (is_name_surrogate_reparse(dst)) {
            all_ok = false;
            break;
        }
        fs::create_directories(dst.parent_path(), iec);
        if (iec) {
            all_ok = false;
            break;
        }
        if (fs::exists(dst, iec) && !iec) {
            fs::path old_dst = dst;
            old_dst += L".old";
            fs::remove(old_dst, iec);
            iec.clear();
            fs::rename(dst, old_dst, iec);
            if (iec) {
                all_ok = false;
                break;
            }
            moved_aside.emplace_back(dst, old_dst);
        } else {
            newly_created.push_back(dst);
        }
        iec.clear();
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, iec);
        if (iec) {
            all_ok = false;
            break;
        }
    }
    if (all_ok) {
        for (const auto &mv : moved_aside) {
            std::error_code rm_ec;
            fs::remove(mv.second, rm_ec);
        }
        fs::remove_all(rb, ec);
        return true;
    }
    undo_all();
    MessageBoxW(nullptr, L"Could not restore all previous binaries from OveredV.rollback. Existing install was kept intact.",
                L"OveredV Rollback Failed", MB_OK | MB_ICONERROR);
    return false;
}

bool win_relaunch_updated_setup(const std::filesystem::path &exe_dir, bool skip_menu,
                                const std::vector<std::string> &extra_args,
                                const wchar_t *restart_title = nullptr)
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
                               L"ACV_90FPS",        L"ACV_120FPS",
                               L"ACV_SP_60FPS",
                               L"ACV_LAUNCHER_PAD_KEYS",
                               L"ACV_LAUNCHER_PAD_MAP", L"ACV_LAUNCHER_JQ_NATIVE",
                               L"PS3_GAME_MODULE",  L"ACV_EBOOT",
                               L"PS3_VFS_ROOT",     L"PS3_LIBSRE_IMAGE",
                               L"PS3_LIBSPURS_JQ_IMAGE", L"OVEREDV_SETUP_ONLY",
                               L"OVEREDV_OPEN_SETUP"})
        SetEnvironmentVariableW(key, nullptr);
    if (!skip_menu) {
        for (const wchar_t *key : {L"OVERED_TITLE",     L"PS3_HDD0_ROOT",
                                   L"PS3_HDD1_ROOT",    L"PS3_SAVEDATA_ROOT",
                                   L"PS3_SAVEDATA_IMPORT_ROOT", L"ACV_DEFAULT_SAVEDATA_ROOT",
                                   L"PS3_SHADER_CACHE", L"PS3_NP_COMM_ID",
                                   L"PS3_NP_SERVICE_ID", L"PS3_NP_PRESENCE_TITLE",
                                   L"PS3_NP_PRESENCE_COMMENT", L"SPURS_ROUND_NOTIFY_SKIP",
                                   L"PS3_RIF_KEY",      L"PS3_TITLE"})
            SetEnvironmentVariableW(key, nullptr);
    }
    if (restart_title && *restart_title) {
        SetEnvironmentVariableW(L"OVERED_TITLE", restart_title);
    }
    // Clear OVEREDV_DATA_DIR unless portable mode is explicitly active, so data-dir
    // migration takes effect immediately on restart instead of sticking to the old dir.
    const std::string pm = env_u8("OVEREDV_PORTABLE_MODE");
    if (pm.empty() || pm == "standard" || pm == "custom") {
        SetEnvironmentVariableW(L"OVEREDV_DATA_DIR", nullptr);
    }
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
    fs::create_directories(gd / "dev_hdd1" / "cache", ec);
    fs::create_directories(gd / "savedata", ec);
    fs::create_directories(data_dir / "shader_cache", ec);

    const bool deferred_hub = (env_u8("OVEREDV_SETUP_ONLY") == "1");
    const std::string env_title = env_u8("OVERED_TITLE");
    const std::string map_title = env_map.count("OVERED_TITLE") ? env_map.at("OVERED_TITLE") : "";
    const bool is_acvd_launch =
        (overed::title_id_from_key(env_title.c_str()) == overed::TitleId::Acvd) ||
        (overed::title_id_from_key(map_title.c_str()) == overed::TitleId::Acvd);
    const fs::path title_root = is_acvd_launch ? (data_dir / "acvd") : data_dir;
    const fs::path title_gd   = title_root / "gamedata";
    fs::create_directories(title_gd / "dev_hdd0", ec);
    fs::create_directories(title_gd / "dev_hdd1" / "cache", ec);
    fs::create_directories(title_gd / "savedata", ec);
    fs::create_directories(title_root / "shader_cache", ec);
    for (const auto& kv : env_map) set_ev(kv.first.c_str(), kv.second);
    set_ev("LC_NUMERIC", "C");
    if (!deferred_hub) {
        const auto& tdesc = overed::title_descriptor(
            is_acvd_launch ? overed::TitleId::Acvd : overed::TitleId::Acv);
        set_ev_default("PS3_HDD0_ROOT", wide_to_utf8((title_gd / "dev_hdd0").wstring()));
        set_ev_default("PS3_HDD1_ROOT", wide_to_utf8((title_gd / "dev_hdd1").wstring()));
        set_ev_default("PS3_SAVEDATA_ROOT", wide_to_utf8((title_gd / "savedata").wstring()));
        set_ev_default("PS3_NP_COMM_ID", tdesc.np_comm_id);
        set_ev_default("PS3_NP_SERVICE_ID", tdesc.np_service_id);
        set_ev_default("PS3_NP_PRESENCE_TITLE", tdesc.presence_title);
        set_ev_default("PS3_TITLE", is_acvd_launch ? "OveredV - Armored Core: Verdict Day [ALPHA]"
                                                   : "OveredV - Armored Core V");
        set_ev_default("SPURS_ROUND_NOTIFY_SKIP",
                       is_acvd_launch ? "48859180,01E28F80,01E29000,01E29080"
                                      : "40459180,01D7A980,01D7AA00");
        set_ev_default("PS3_SHADER_CACHE", wide_to_utf8((title_root / "shader_cache").wstring()));
    } else {
        /* Deferred multi-title Hub: never pre-bind ACV's game module/VFS/EBOOT so picking
         * either Armored Core V or Armored Core: Verdict Day boots directly in-process. */
        for (const wchar_t* key : {L"PS3_GAME_MODULE", L"ACV_EBOOT", L"PS3_VFS_ROOT",
                                   L"PS3_LIBSRE_IMAGE", L"PS3_LIBSPURS_JQ_IMAGE",
                                   L"PS3_HDD0_ROOT", L"PS3_HDD1_ROOT", L"PS3_SAVEDATA_ROOT",
                                   L"SPURS_ROUND_NOTIFY_SKIP"}) {
            SetEnvironmentVariableW(key, nullptr);
        }
        set_ev_default("PS3_TITLE", "OveredV");
        set_ev_default("PS3_SHADER_CACHE", wide_to_utf8((data_dir / "shader_cache").wstring()));
    }
    {
        const fs::path dst_mp3 = gd / "dev_flash" / "sys" / "external" / "flashMP3.pic";
        if (!fs::is_regular_file(dst_mp3, ec) || ec) {
            const fs::path mp3_cands[] = {
                title_root / "work" / "firmware" / "flashMP3.pic",
                data_dir / "work" / "firmware" / "flashMP3.pic",
                data_dir / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic",
                data_dir / "acvd" / "work" / "firmware" / "flashMP3.pic",
            };
            for (const auto& cand : mp3_cands) {
                std::error_code cec;
                if (fs::is_regular_file(cand, cec) && !cec && fs::file_size(cand, cec) >= 256u && !cec) {
                    fs::create_directories(dst_mp3.parent_path(), cec);
                    if (!cec) fs::copy_file(cand, dst_mp3, fs::copy_options::overwrite_existing, cec);
                    break;
                }
            }
        }
    }
    if (fs::is_directory(gd / "dev_flash", ec)) {
        set_ev_default("PS3_DEV_FLASH", wide_to_utf8((gd / "dev_flash").wstring()));
    }

    /* Shared runtime settings */
    set_ev_default("PS3_VERBOSE", "0");
    set_ev("SPU_INTERP_UNLIFTED", "1");
    set_ev_default("AUDIO_LAG_BLOCKS", "2");
    set_ev("YDKJ_NO_REENTRY_ISO", "1");
    set_ev("SPURS_PM_SONY_ABI", "1");
    set_ev("SPURS_PM_YIELD_AFTER", "64");
    set_ev_default("SPURS_BOOST_MULTI_SPUS", "4");
    set_ev_default("GCM_JUMP_PARK_WAIT_MS", "3000");
    set_ev_default("RSX_WRITE_COLOR_MAX_LOCAL_PX", "65536");
    set_ev("LIBSRE_LLE", "1");
    set_ev("LIBSRE_LLE_ONLY",
           "0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,"
           "C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F");

    /* Optional ACV DLC .rap -> PS3_RIF_KEY (skipped for ACVD so ACV's key never leaks). */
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
    if (!is_acvd_launch && GetEnvironmentVariableW(L"PS3_RIF_KEY", nullptr, 0) == 0 &&
        !rap.empty() && fs::is_regular_file(rap_py, ec)) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (CreatePipe(&rd, &wr, &sa, 0)) {
            SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
            std::wstring cmd = quote_win_arg_w(utf8_to_wide(python_bin)) + L" -E -B -X utf8 " +
                               quote_win_arg_w(rap_py.wstring()) + L" " +
                               quote_win_arg_w(rap.wstring()) + L" --hex";
            HANDLE h_nul_rap = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
            si.hStdInput = (h_nul_rap != INVALID_HANDLE_VALUE) ? h_nul_rap : nullptr;
            si.hStdOutput = wr;
            si.hStdError = (h_nul_rap != INVALID_HANDLE_VALUE) ? h_nul_rap : nullptr;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> mcmd(cmd.begin(), cmd.end());
            mcmd.push_back(L'\0');
            BOOL ok = CreateProcessW(nullptr, mcmd.data(), nullptr, nullptr, TRUE,
                                     CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
            if (h_nul_rap != INVALID_HANDLE_VALUE) CloseHandle(h_nul_rap);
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

    set_ev("OVEREDV_SRC_ROOT", path_u8(src_root));
    const fs::path pr_dir = src_root / "ps3recomp";
    if (fs::is_directory(pr_dir, ec)) set_ev("OVEREDV_PS3RECOMP_DIR", path_u8(pr_dir));
    std::wstring cmd = quote_win_arg_w(host_exe.wstring());
    if (!deferred_hub && env_map.count("ACV_EBOOT") && !env_map.at("ACV_EBOOT").empty()) {
        cmd += L" " + quote_win_arg_w(utf8_to_wide(env_map.at("ACV_EBOOT")));
    }
    for (const auto& a : extra_args) cmd += L" " + quote_win_arg_w(utf8_to_wide(a));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    HANDLE h_log = INVALID_HANDLE_VALUE;
    HANDLE h_nul_in = INVALID_HANDLE_VALUE;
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
            h_nul_in = CreateFileW(L"NUL", GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, &sa_log,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = (h_nul_in != INVALID_HANDLE_VALUE) ? h_nul_in : nullptr;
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
    if (h_nul_in != INVALID_HANDLE_VALUE) CloseHandle(h_nul_in);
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
    if (ec_host == 44 || ec_host == 45 || ec_host == 47)
    {
        const bool skip_menu_relaunch = (ec_host == 45 || ec_host == 47);
        const wchar_t* title_key = (ec_host == 47) ? L"acvd" : (ec_host == 45 ? L"acv" : nullptr);
        return win_relaunch_updated_setup(host_exe.parent_path().parent_path(), skip_menu_relaunch,
                                          extra_args, title_key)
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
    bool legacy_setup = false;
    bool portable_cli = false;
    bool safe_mode_cli = false;
    bool rollback_cli = false;
    bool uninstall_cli = false;
    bool uninstall_keep_saves = true;
    bool uninstall_yes = false;
    std::string uninstall_backup_zip;
    std::vector<std::string> game_args;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](std::string& dst) {
            if (i + 1 < argc) dst = argv[++i];
        };
        if (a == "-h" || a == "--help") {
            std::printf("Usage: overedv-setup [--setup] [--legacy-setup] [--portable] [--safe-mode] [--rollback] [--uninstall [--keep-saves|--remove-saves] [--backup-saves ZIP] [--yes]] [--src-root DIR] [--ps3recomp DIR] [--data-dir DIR] [--python BIN]\n");
            return 0;
        } else if (a == "--legacy-setup") legacy_setup = true;
        else if (a == "--setup" || a == "--reconfigure") force_setup = true;
        else if (a == "--portable") portable_cli = true;
        else if (a == "--safe-mode") safe_mode_cli = true;
        else if (a == "--rollback") rollback_cli = true;
        else if (a == "--uninstall") uninstall_cli = true;
        else if (a == "--keep-saves") uninstall_keep_saves = true;
        else if (a == "--remove-saves") uninstall_keep_saves = false;
        else if (a == "--backup-saves") need(uninstall_backup_zip);
        else if (a == "--yes" || a == "-y") uninstall_yes = true;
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
    paths.legacy_sibling = fs::is_regular_file(u8_path(exe_dir) / "overedv_game.dll", path_ec) ||
                           fs::is_regular_file(u8_path(exe_dir) / "acvd" / "overedvd_game.dll", path_ec);
#else
    const std::string image = env_u8("APPIMAGE");
    fs::path executable = image.empty() ? fs::read_symlink("/proc/self/exe", path_ec) : fs::canonical(u8_path(image), path_ec);
    paths.app_dir = path_u8(executable.parent_path());
    const auto appdir = u8_path(paths.app_dir);
    paths.legacy_sibling = fs::is_regular_file(appdir / "overedv_game.so", path_ec) ||
                           fs::is_regular_file(appdir / "gamedata/acv_paths.env", path_ec) ||
                           fs::is_regular_file(appdir / "acvd/overedvd_game.so", path_ec) ||
                           fs::is_regular_file(appdir / "acvd/gamedata/acvd_paths.env", path_ec);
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
    paths.custom_override_dir = acv::maint::read_custom_data_dir_override();
    paths.custom_target_writable = !paths.custom_override_dir.empty() &&
                                   acv::maint::detail::probe_dir_writable(u8_path(paths.custom_override_dir));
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

    if (uninstall_cli) {
        acv::maint::SingleInstanceGuard uninstall_guard;
        {
            std::string gerr;
            if (!uninstall_guard.acquire(app.data_dir, &gerr)) {
                std::fprintf(stderr, "OveredV Uninstall: Close running OveredV before uninstalling (%s)\n", gerr.c_str());
#ifdef _WIN32
                if (GetConsoleWindow() == nullptr) {
                    MessageBoxW(nullptr, utf8_to_wide("Please close OveredV before uninstalling.\n\n" + gerr).c_str(),
                                L"OveredV - Uninstall Blocked", MB_OK | MB_ICONWARNING);
                }
#endif
                return 1;
            }
        }
        std::string why;
        if (!acv::maint::is_safe_uninstall_target(app.data_dir, &why)) {
            std::fprintf(stderr, "OveredV Uninstall: %s (%s)\n", why.c_str(), app.data_dir.c_str());
#ifdef _WIN32
            if (GetConsoleWindow() == nullptr) {
                MessageBoxW(nullptr, utf8_to_wide("Cannot uninstall:\n" + why + "\n\nFolder: " + app.data_dir).c_str(),
                            L"OveredV - Uninstall", MB_OK | MB_ICONWARNING);
            }
#endif
            return 1;
        }
        bool confirmed = uninstall_yes;
        if (!confirmed) {
            const std::string prompt =
                "Remove OveredV build files, tools, caches, and config from:\n" + app.data_dir + "\n\n" +
                (uninstall_keep_saves
                     ? "Your save data (gamedata/savedata & gamedata/profiles) will be KEPT."
                     : "WARNING: Your save data WILL BE DELETED (--remove-saves).") +
                "\nUnrelated files in the folder will not be touched.";
#ifdef _WIN32
            if (GetConsoleWindow() == nullptr) {
                confirmed = (MessageBoxW(nullptr, utf8_to_wide(prompt + "\n\nContinue with uninstall?").c_str(),
                                         L"OveredV - Confirm Uninstall",
                                         MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES);
            } else
#endif
            {
                std::printf("%s\nContinue? [y/N]: ", prompt.c_str());
                std::fflush(stdout);
                char ans[16]{};
                if (std::fgets(ans, sizeof(ans), stdin)) {
                    confirmed = (ans[0] == 'y' || ans[0] == 'Y');
                }
            }
        }
        if (!confirmed) {
            std::printf("Uninstall cancelled.\n");
            return 0;
        }
        acv::maint::UninstallOptions uopts;
        uopts.keep_saves = uninstall_keep_saves;
        uopts.export_saves_zip_path = uninstall_backup_zip;
        uopts.clear_custom_pointer = true;
        uopts.portable_app_dir = paths.app_dir;
        uopts.remove_portable_txt = resolved.portable_txt_present;
        const auto ures = acv::maint::uninstall_overedv_data(app.data_dir, uopts);
        std::printf("%s\n", ures.message.c_str());
#ifdef _WIN32
        if (GetConsoleWindow() == nullptr) {
            MessageBoxW(nullptr, utf8_to_wide(ures.message).c_str(),
                        ures.ok ? L"OveredV - Uninstall Complete" : L"OveredV - Uninstall Failed",
                        MB_OK | (ures.ok ? MB_ICONINFORMATION : MB_ICONERROR));
        }
#endif
        return ures.ok ? 0 : 1;
    }

    fs::create_directories(u8_path(app.data_dir), path_ec);
    auto absolute_data = fs::weakly_canonical(u8_path(app.data_dir), path_ec);
    if (!path_ec) app.data_dir = path_u8(absolute_data);
    setup_export("OVEREDV_DATA_DIR", app.data_dir);
    setup_export("OVEREDV_APP_DIR", paths.app_dir);
    setup_export("OVEREDV_PORTABLE_MODE", resolved.portable_mode);
    setup_export("OVEREDV_PORTABLE_FALLBACK", resolved.portable_fallback ? "1" : "0");
    if (safe_mode_cli) {
        setup_export("OVEREDV_SAFE_MODE", "1");
    }

#ifdef _WIN32
    if (win_apply_pending_rollback(u8_path(app.data_dir), u8_path(exe_dir), rollback_cli)) {
        return win_relaunch_updated_setup(u8_path(exe_dir), false, game_args) ? 0 : 1;
    }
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
    if (has_win_host && !legacy_setup && screenshot_path.empty()) {
        std::map<std::string, std::string> env_map;
        const std::filesystem::path dd(utf8_to_wide(app.data_dir));
        const bool is_acvd_req = (overed::title_id_from_key(env_u8("OVERED_TITLE").c_str()) == overed::TitleId::Acvd);
        const bool no_ui_req = !env_u8("PS3_NO_USER_INPUT").empty() && env_u8("PS3_NO_USER_INPUT") != "0";
        bool explicit_elf_arg = false;
        for (size_t i = 0; i < game_args.size(); ++i) {
            const auto& a = game_args[i];
            if (a.empty()) continue;
            if (a == "--psnr" || a == "--rpcn" || a == "--username" || a == "--world" ||
                a == "--world-pubkey" || a == "--profile" || a == "--title" || a == "--data-dir") {
                ++i; // skip flag value token
                continue;
            }
            if (a[0] != '-') {
                explicit_elf_arg = true;
                break;
            }
        }
        /* Always boot interactive sessions in Deferred Multi-Title Hub Mode so neither
         * ACV nor ACVD is prematurely dlopen'd before the user picks a title in the Hub
         * (also supports Skip Launcher inside acv_launcher_hub_setup_boot). Only pre-resolve
         * directly for headless PS3_NO_USER_INPUT=1 runs or explicit CLI EBOOT launches. */
        const bool direct_boot = !force_setup && (no_ui_req || explicit_elf_arg);
        const bool ready = direct_boot ? win_game_ready(dd, env_map, is_acvd_req) : false;
        if (!direct_boot || !ready) {
            setup_export("OVEREDV_SETUP_ONLY", "1");
            if (force_setup) setup_export("OVEREDV_OPEN_SETUP", "1");
            env_map.clear();
        } else if (explicit_elf_arg) {
            env_map.erase("ACV_EBOOT");
        }
        const std::filesystem::path cached_py = dd / "tools" / "python" / "python.exe";
        std::string py_use = std::filesystem::is_regular_file(cached_py, win_ec)
            ? wide_to_utf8(cached_py.wstring()) : app.python_bin;
        return win_launch_host(win_host_exe, dd, std::filesystem::path(utf8_to_wide(app.src_root)),
                               py_use, env_map, game_args);
    }
#else
    if (rollback_cli) {
        const std::string appimage = env_u8("APPIMAGE");
        const auto rres = acv::maint::apply_rollback(app.data_dir, appimage);
        std::printf("%s\n", rres.message.c_str());
        return rres.ok ? 0 : 1;
    }
    (void)force_setup;
    (void)legacy_setup;
    (void)game_args;
#endif

    acv::maint::SingleInstanceGuard setup_guard;
    load_setup_ui_language(app.data_dir);
    if (screenshot_path.empty()) {
        std::string gerr;
        if (!setup_guard.acquire(app.data_dir, &gerr)) {
            std::fprintf(stderr, "overedv-setup: %s\n", gerr.c_str());
#ifdef _WIN32
            acv::maint::focus_existing_overedv_window();
            MessageBoxW(nullptr, utf8_to_wide(gerr).c_str(),
                        L"OveredV Already Running", MB_OK | MB_ICONINFORMATION);
#endif
            return 0;
        }
    }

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
                "RPCS3 (*.AppImage *.appimage *rpcs3* *RPCS3*);;All Files (*)",
                "RPCS3 Executable | *.AppImage *.appimage *rpcs3* *RPCS3*",
                L"RPCS3 Executable (rpcs3.exe)\0*rpcs3*.exe;*.exe\0All Files (*.*)\0*.*\0"),
                app.override_rpcs3);
        } else if (act == ACT_CHANGE_DATA_DIR) {
            auto pr = pick_os_path(win, false, "Select OveredV Install / Data Folder (e.g. D:\\Games\\OveredV)");
            if (!pr.backend_available) {
                std::lock_guard<std::mutex> lk(app.mtx);
                app.bootstrap_status = "No native folder picker found - set OVEREDV_DATA_DIR to choose a custom folder.";
            } else if (!pr.path.empty()) {
                std::string perr;
                if (acv::maint::write_custom_data_dir_override(pr.path, &perr)) {
                    {
                        std::lock_guard<std::mutex> lk(app.mtx);
                        app.data_dir = acv::maint::read_custom_data_dir_override();
                        if (app.data_dir.empty()) app.data_dir = pr.path;
                        app.bootstrap_status = "Install folder set to: " + app.data_dir;
                    }
                    setup_export("OVEREDV_DATA_DIR", app.data_dir);
                    setup_export("OVEREDV_PORTABLE_MODE", "custom");
                    app.start_scan();
                } else {
                    std::lock_guard<std::mutex> lk(app.mtx);
                    app.bootstrap_status = "Cannot use folder: " + perr;
                }
            }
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
        } else if (act == ACT_TOGGLE_UI_LANG) {
            const auto next_loc = acv::cycle_ui_locale(acv::i18n_locale(), +1);
            acv::i18n_set_locale(next_loc);
            save_setup_ui_language(app.data_dir, next_loc);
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
    Uint64 cancel_arm_ms = 0;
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
                        const int act = hits[static_cast<size_t>(focus_idx)].action;
                        const Uint64 now = SDL_GetTicks64();
                        if (act == ACT_CANCEL_BUILD) {
                            if (now <= cancel_arm_ms) {
                                cancel_arm_ms = 0;
                                dispatch_action(act);
                            } else {
                                cancel_arm_ms = now + 3500u;
                                std::lock_guard<std::mutex> lk(app.mtx);
                                app.bootstrap_status = "Press A again within 3s to cancel active build.";
                            }
                        } else if (act == ACT_QUIT) {
                            if (now <= quit_arm_ms) {
                                quit_arm_ms = 0;
                                dispatch_action(act);
                            } else {
                                quit_arm_ms = now + 3500u;
                                quit_hint_active = true;
                                std::lock_guard<std::mutex> lk(app.mtx);
                                app.bootstrap_status = "Press A again within 3s to exit Setup.";
                            }
                        } else {
                            dispatch_action(act);
                        }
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
    setup_guard.release();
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

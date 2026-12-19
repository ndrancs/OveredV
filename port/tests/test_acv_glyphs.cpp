#include "acv_glyphs.h"
#include "acv_input.h"

#include <cassert>
#include <cstdio>
#include <vector>

using namespace acv;

namespace {

uint64_t hash_cell_rgba(const std::vector<uint8_t>& rgba, const GlyphCellRect& c)
{
    uint64_t h = 0xCBF29CE484222325ull;
    const uint32_t x0 = c.gx * 4u;
    const uint32_t y0 = c.gy * 4u;
    const uint32_t x1 = (c.gx + c.gw) * 4u;
    const uint32_t y1 = (c.gy + c.gh) * 4u;
    for (uint32_t y = y0; y < y1; ++y) {
        const uint8_t* row = rgba.data() + (static_cast<size_t>(y) * kGlyphAtlasW + x0) * 4u;
        const size_t nbytes = static_cast<size_t>(x1 - x0) * 4u;
        for (size_t i = 0; i < nbytes; ++i) {
            h ^= row[i];
            h *= 0x100000001B3ull;
        }
    }
    return h;
}

void verify_atlas_geometry_and_margins(const std::vector<uint8_t>& rgba, const char* label)
{
    assert(rgba.size() == static_cast<size_t>(kGlyphAtlasW) * kGlyphAtlasH * 4u);
    size_t count = 0;
    const GlyphCellRect* cells = glyph_cell_table(&count);
    assert(count == 25u);

    /* Track which pixels belong to any cell's safe interior. */
    std::vector<uint8_t> allowed(static_cast<size_t>(kGlyphAtlasW) * kGlyphAtlasH, 0u);
    for (size_t i = 0; i < count; ++i) {
        const GlyphCellRect& c = cells[i];
        const uint32_t sx0 = c.gx * 4u + kGlyphSafePadPx;
        const uint32_t sy0 = c.gy * 4u + kGlyphSafePadPx;
        const uint32_t sx1 = (c.gx + c.gw) * 4u - kGlyphSafePadPx;
        const uint32_t sy1 = (c.gy + c.gh) * 4u - kGlyphSafePadPx;
        assert(sx1 > sx0 && sy1 > sy0);

        size_t lit_pixels = 0;
        for (uint32_t y = sy0; y < sy1; ++y) {
            for (uint32_t x = sx0; x < sx1; ++x) {
                allowed[static_cast<size_t>(y) * kGlyphAtlasW + x] = 1u;
                const uint8_t a = rgba[(static_cast<size_t>(y) * kGlyphAtlasW + x) * 4u + 3u];
                if (a >= 128u) lit_pixels++;
            }
        }
        const size_t area = static_cast<size_t>(sx1 - sx0) * (sy1 - sy0);
        if (lit_pixels * 20u < area) {
            std::fprintf(stderr, "FAIL: %s glyph '%c' coverage too low (%zu / %zu)\n",
                         label, c.ch, lit_pixels, area);
            assert(false);
        }
    }

    /* Every pixel outside the 5px-padded safe interior (including all cell borders & gutters)
     * MUST have alpha == 0 to prevent UVCLAMP / mip bleed. */
    for (uint32_t y = 0; y < kGlyphAtlasH; ++y) {
        for (uint32_t x = 0; x < kGlyphAtlasW; ++x) {
            if (!allowed[static_cast<size_t>(y) * kGlyphAtlasW + x]) {
                const uint8_t a = rgba[(static_cast<size_t>(y) * kGlyphAtlasW + x) * 4u + 3u];
                if (a != 0u) {
                    std::fprintf(stderr, "FAIL: %s non-zero alpha=%u outside safe margin at (%u,%u)\n",
                                 label, a, x, y);
                    assert(false);
                }
            }
        }
    }
}

} // namespace

int main()
{
    /* 1. Rasterize all 4 clean-room 1024x512 RGBA8 families and verify geometry, margins, distinctness. */
    const size_t atlas_bytes = static_cast<size_t>(kGlyphAtlasW) * kGlyphAtlasH * 4u;
    std::vector<uint8_t> ps_rgba(atlas_bytes);
    std::vector<uint8_t> kbm_rgba(atlas_bytes);
    std::vector<uint8_t> x360_rgba(atlas_bytes);
    std::vector<uint8_t> deck_rgba(atlas_bytes);

    constexpr uint64_t kEnHash = 0xDF5A28136934FF8Dull;
    glyph_rasterize_atlas_rgba8(GlyphScheme::PlayStation, kDefaultPadKeys, "", true, kEnHash, ps_rgba.data());
    glyph_rasterize_atlas_rgba8(GlyphScheme::Kbm,         kDefaultPadKeys, "", true, kEnHash, kbm_rgba.data());
    glyph_rasterize_atlas_rgba8(GlyphScheme::Xbox360,     kDefaultPadKeys, "", true, kEnHash, x360_rgba.data());
    glyph_rasterize_atlas_rgba8(GlyphScheme::SteamDeck,   kDefaultPadKeys, "", true, kEnHash, deck_rgba.data());

    verify_atlas_geometry_and_margins(ps_rgba,   "PlayStation");
    verify_atlas_geometry_and_margins(kbm_rgba,  "KB+M Type-A");
    verify_atlas_geometry_and_margins(x360_rgba, "Xbox 360");
    verify_atlas_geometry_and_margins(deck_rgba, "Steam Deck");

    const uint64_t ps_h   = glyph_fnv1a64(ps_rgba.data(), atlas_bytes);
    const uint64_t kbm_h  = glyph_fnv1a64(kbm_rgba.data(), atlas_bytes);
    const uint64_t x360_h = glyph_fnv1a64(x360_rgba.data(), atlas_bytes);
    const uint64_t deck_h = glyph_fnv1a64(deck_rgba.data(), atlas_bytes);
    assert(ps_h != kbm_h && ps_h != x360_h && ps_h != deck_h);
    assert(kbm_h != x360_h && kbm_h != deck_h && x360_h != deck_h);

    /* 1b. Dynamic KB+M responds live to Control Scheme preset changes (AC6 / IJKL / mouse_look). */
    std::vector<uint8_t> kbm_ac6(atlas_bytes);
    std::vector<uint8_t> kbm_ijkl(atlas_bytes);
    std::vector<uint8_t> kbm_nomouse(atlas_bytes);
    glyph_rasterize_atlas_rgba8(GlyphScheme::Kbm, kAc6ModernPadKeys, "", true,  kEnHash, kbm_ac6.data());
    glyph_rasterize_atlas_rgba8(GlyphScheme::Kbm, kIjklLeftPadKeys,  "", true,  kEnHash, kbm_ijkl.data());
    glyph_rasterize_atlas_rgba8(GlyphScheme::Kbm, kDefaultPadKeys,   "", false, kEnHash, kbm_nomouse.data());
    verify_atlas_geometry_and_margins(kbm_ac6,     "KB+M AC6");
    verify_atlas_geometry_and_margins(kbm_ijkl,    "KB+M IJKL");
    verify_atlas_geometry_and_margins(kbm_nomouse, "KB+M NoMouseLook");

    const uint64_t ac6_h     = glyph_fnv1a64(kbm_ac6.data(), atlas_bytes);
    const uint64_t ijkl_h    = glyph_fnv1a64(kbm_ijkl.data(), atlas_bytes);
    const uint64_t nomouse_h = glyph_fnv1a64(kbm_nomouse.data(), atlas_bytes);
    assert(ac6_h != kbm_h && ijkl_h != kbm_h && ijkl_h != ac6_h && nomouse_h != kbm_h);

    /* 1c. Dynamic PAD_MAP swaps gamepad prompt icons accurately (commas, semicolons, spaces). */
    std::vector<uint8_t> x360_swapped(atlas_bytes);
    glyph_rasterize_atlas_rgba8(GlyphScheme::Xbox360, kDefaultPadKeys, "cross=circle; circle=cross",
                                false, kEnHash, x360_swapped.data());
    const GlyphCellRect* cells = glyph_cell_table();
    /* cells[4] = 'e' (circle/B), cells[5] = 'f' (cross/A). */
    assert(hash_cell_rgba(x360_rgba, cells[4]) != hash_cell_rgba(x360_rgba, cells[5]));
    assert(hash_cell_rgba(x360_swapped, cells[4]) == hash_cell_rgba(x360_rgba, cells[5]));
    assert(hash_cell_rgba(x360_swapped, cells[5]) == hash_cell_rgba(x360_rgba, cells[4]));

    /* Invalid PAD_MAP target falls back to default button rather than drawing an empty cell. */
    std::vector<uint8_t> x360_badmap(atlas_bytes);
    glyph_rasterize_atlas_rgba8(GlyphScheme::Xbox360, kDefaultPadKeys, "cross=bogus_btn",
                                false, kEnHash, x360_badmap.data());
    verify_atlas_geometry_and_margins(x360_badmap, "Xbox 360 BadMapFallback");
    assert(hash_cell_rgba(x360_badmap, cells[5]) == hash_cell_rgba(x360_rgba, cells[5]));

    /* Chord + menu: prefix bindings in PAD_KEYS render compact valid keycaps. */
    std::vector<uint8_t> kbm_chords(atlas_bytes);
    glyph_rasterize_atlas_rgba8(GlyphScheme::Kbm,
                                "r2=shift+mouse1; cross=menu:enter|space l1=ctrl+r",
                                "", true, kEnHash, kbm_chords.data());
    verify_atlas_geometry_and_margins(kbm_chords, "KB+M Chords");
    assert(hash_cell_rgba(kbm_chords, cells[9]) != hash_cell_rgba(kbm_rgba, cells[9])); /* r2 */
    assert(hash_cell_rgba(kbm_chords, cells[5]) == hash_cell_rgba(kbm_rgba, cells[5])); /* cross prefers non-menu space */

    /* 1d. Regional HOLD pill changes for FR / DE / IT / ES hashes. */
    std::vector<uint8_t> fr_rgba(atlas_bytes);
    glyph_rasterize_atlas_rgba8(GlyphScheme::Kbm, kDefaultPadKeys, "", true, 0x1307A5EF765B876Bull, fr_rgba.data());
    assert(hash_cell_rgba(fr_rgba, cells[18]) != hash_cell_rgba(kbm_rgba, cells[18]));

    /* 2. Controller-name auto-detection maps Steam Deck / Xbox / PlayStation accurately. */
    assert(glyph_scheme_from_controller_name("Steam Virtual Gamepad") == GlyphScheme::SteamDeck);
    assert(glyph_scheme_from_controller_name("Valve Steam Deck Controller") == GlyphScheme::SteamDeck);
    assert(glyph_scheme_from_controller_name("Xbox 360 Controller") == GlyphScheme::Xbox360);
    assert(glyph_scheme_from_controller_name("Microsoft X-Box One Pad") == GlyphScheme::Xbox360);
    assert(glyph_scheme_from_controller_name("8BitDo Ultimate Wireless") == GlyphScheme::Xbox360);
    assert(glyph_scheme_from_controller_name("Sony DualSense Wireless Controller") == GlyphScheme::PlayStation);
    assert(glyph_scheme_from_controller_name("PS3 DualShock 3") == GlyphScheme::PlayStation);
    assert(glyph_scheme_from_controller_name(nullptr) == GlyphScheme::PlayStation);

    /* 3. All 6 shipped PS3 regional s1_ps3 hashes recognized. */
    assert(glyph_is_known_ps3_hash(0xDF5A28136934FF8Dull));
    assert(glyph_is_known_ps3_hash(0xF9102B2ED257D8EAull));
    assert(glyph_is_known_ps3_hash(0x1307A5EF765B876Bull));
    assert(glyph_is_known_ps3_hash(0x4D2603686F1EC3C0ull));
    assert(glyph_is_known_ps3_hash(0xDAA7888F9DDDBA26ull)); /* ACVD BLUS31194 */
    assert(glyph_is_known_ps3_hash(0x59527377EEBAE77Dull));
    assert(glyph_is_known_ps3_hash(0xE5F4C49E03F2CCDDull));
    assert(!glyph_is_known_ps3_hash(0x123456789ABCDEF0ull));

    /* 4. Auto scheme arbitration: KB+M <-> Controller switching. */
    GlyphSchemeTracker tr;
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    tr.set_kbm_enabled(false);
    assert(tr.active_scheme() == GlyphScheme::PlayStation);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::PlayStation);

    tr.set_kbm_enabled(true);
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    tr.on_gamepad_activity(GlyphScheme::Xbox360);
    assert(tr.active_scheme() == GlyphScheme::Xbox360);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::Kbm);
    tr.on_gamepad_activity(GlyphScheme::SteamDeck);
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    tr.set_keys_out(true);
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);
    tr.set_keys_out(false);
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    tr.set_mode(GlyphMode::PlayStation);
    assert(tr.active_scheme() == GlyphScheme::PlayStation);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::PlayStation);

    tr.set_mode(GlyphMode::Xbox360);
    assert(tr.active_scheme() == GlyphScheme::Xbox360);

    tr.set_mode(GlyphMode::SteamDeck);
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);

    tr.set_mode(GlyphMode::Kbm);
    tr.set_kbm_enabled(false);
    tr.on_gamepad_activity(GlyphScheme::PlayStation);
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    tr.set_mode(GlyphMode::Auto);
    assert(tr.active_scheme() == GlyphScheme::PlayStation);

    /* 5. Standalone SDF Mouse-RMB icon sprite for top-bar Back prompt (160x92 wide badge). */
    std::vector<uint8_t> rmb_icon(160u * 92u * 4u, 0u);
    glyph_rasterize_mouse_icon_rgba8(2, 160u, 92u, rmb_icon.data());
    size_t opaque_px = 0, orange_px = 0;
    for (size_t i = 0; i < 160u * 92u; ++i) {
        const uint8_t r = rmb_icon[i * 4 + 0];
        const uint8_t g = rmb_icon[i * 4 + 1];
        const uint8_t b = rmb_icon[i * 4 + 2];
        const uint8_t a = rmb_icon[i * 4 + 3];
        if (a > 200u) {
            opaque_px++;
            if (r > 200u && g > 90u && b < 110u) orange_px++;
        }
    }
    assert(opaque_px > 2500u && orange_px > 200u);
    assert(rmb_icon[3] == 0u); /* corner stays transparent */

    std::printf("[test_acv_glyphs] ALL PASSED (ps=0x%016llX kbm=0x%016llX x360=0x%016llX deck=0x%016llX ijkl=0x%016llX)\n",
                static_cast<unsigned long long>(ps_h),
                static_cast<unsigned long long>(kbm_h),
                static_cast<unsigned long long>(x360_h),
                static_cast<unsigned long long>(deck_h),
                static_cast<unsigned long long>(ijkl_h));
    return 0;
}

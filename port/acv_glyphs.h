#pragma once

#include <cstddef>
#include <cstdint>

namespace acv {

inline constexpr uint32_t kGlyphAtlasW    = 1024u;
inline constexpr uint32_t kGlyphAtlasH    = 512u;
inline constexpr uint32_t kGlyphAtlasMips = 5u;
inline constexpr uint32_t kGlyphSafePadPx = 5u; /* >= 4px margin inside each 4x cell */

enum class GlyphScheme : int {
    PlayStation = 0,
    Kbm         = 1,
    Xbox360     = 2,
    SteamDeck   = 3,
};

enum class GlyphMode : int {
    Auto        = 0,
    Kbm         = 1,
    PlayStation = 2,
    Xbox360     = 3,
    SteamDeck   = 4,
};

struct GlyphCellRect {
    char     ch;
    uint16_t gx;
    uint16_t gy;
    uint16_t gw;
    uint16_t gh;
};

/* Pure unit-testable 64-bit FNV-1a, fast 32-bit pre-filter, and controller-name classifier. */
uint64_t             glyph_fnv1a64(const uint8_t* data, size_t len);
uint32_t             glyph_fnv1a32_u32(uint32_t w);
bool                 glyph_is_known_ps3_hash(uint64_t h64);
GlyphScheme          glyph_scheme_from_controller_name(const char* name);
const GlyphCellRect* glyph_cell_table(size_t* out_count = nullptr);
const char*          glyph_hold_label_for_hash(uint64_t ps3_hash64);

/* Clean-room procedural 1024x512 uncompressed RGBA8 atlas rasterizer for s1_ps3.ccm.
 * Generates all 25 glyph cells ('a'..'y') at 4x native resolution using analytical 2D SDFs
 * and bundled SIL OFL Fira Sans Medium SDFs (port/acv_font.h), with dynamic KB+M keycap /
 * mouse silhouettes reflecting pad_keys + mouse_look and dynamic gamepad remapping via pad_map.
 * out_rgba8 must have room for kGlyphAtlasW * kGlyphAtlasH * 4 bytes. */
void glyph_rasterize_atlas_rgba8(
    GlyphScheme scheme,
    const char* pad_keys,
    const char* pad_map,
    bool mouse_look,
    uint64_t ps3_region_hash,
    uint8_t* out_rgba8);

/* Rasterize a single clean-room SDF mouse button icon (highlight: 1=LMB, 2=RMB, 3=MMB)
 * using the exact same SDF style as s1_ps3.ccm (square w==h draws silhouette only;
 * wide w > h*1.35 draws silhouette + sculpted pill badge, e.g. 160x96 -> [Mouse][RMB]). */
void glyph_rasterize_mouse_icon_rgba8(
    int highlight,
    uint32_t w,
    uint32_t h,
    uint8_t* out_rgba8);

/* Pure unit-testable scheme arbitration (Auto vs explicit KB+M/PS3/Xbox360/SteamDeck). */
class GlyphSchemeTracker {
public:
    void set_mode(GlyphMode mode);
    void set_kbm_enabled(bool enabled);
    void set_keys_out(bool keys_out);
    void on_kbm_activity();
    void on_gamepad_activity(GlyphScheme pad_scheme = GlyphScheme::PlayStation);

    GlyphScheme active_scheme() const;
    GlyphMode   mode() const { return mode_; }
    bool        kbm_enabled() const { return kbm_enabled_; }

private:
    GlyphMode   mode_             = GlyphMode::Auto;
    bool        kbm_enabled_      = true;
    bool        keys_out_         = false;
    bool        last_was_gamepad_ = false;
    GlyphScheme last_pad_scheme_  = GlyphScheme::PlayStation;
};

/* Live runtime API (safe no-ops in standalone unit tests). */
void glyphs_install_hooks();
void glyphs_set_mode(GlyphMode mode);
void glyphs_set_kbm_enabled(bool enabled);
void glyphs_set_bindings(const char* pad_keys, const char* pad_map, bool mouse_look);
void glyphs_notify_kbm_activity();
void glyphs_notify_gamepad_activity(GlyphScheme pad_scheme = GlyphScheme::PlayStation);

/* Updates controller-port ownership state used by Auto glyph arbitration. */
void        glyphs_tick(bool keys_out);
/* Returns the currently active prompt glyph scheme (Kbm vs PlayStation/Xbox360/SteamDeck). */
GlyphScheme glyphs_active_scheme();

} // namespace acv

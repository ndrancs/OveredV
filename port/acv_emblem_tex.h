#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace acv {

enum class HeroAcArtKind : int {
    AcvHeadBust = 0,
    AcvdHeadBust = 1,
    AcvFullBody = 2,
};

/* Decode an uncompressed PS3 TPF (fmt=0 DXT1/BC1 or fmt=5 DXT5/BC3) file into RGBA8.
 * Returns true on success and populates out_w, out_h, out_rgba (w*h*4 bytes). */
bool decode_tpf_rgba8(const uint8_t* data, size_t size,
                      unsigned& out_w, unsigned& out_h,
                      std::vector<uint8_t>& out_rgba);

/* Render an Armored Core V equipped emblem blob (0x70C bytes from GPROG.DAT)
 * into a size_px x size_px RGBA8 image using the player's mounted game assets
 * (USRDIR/image/emblem/im%04d.tpf and image/emblem_piece/piece_%03d.tpf).
 * Falls back cleanly to a procedural ACV pilot monogram crest if the save has
 * no emblem or game files are not yet mounted. */
void render_emblem_rgba8(const uint8_t* emblem_blob_or_null,
                         size_t emblem_bytes,
                         const std::string& pilot_name,
                         int size_px,
                         std::vector<uint8_t>& out_rgba,
                         const std::string& gamedata_root = {});

/* Load hero AC card art at runtime from the player's own installed game files
 * (USRDIR/image/install/00.tpf or PS3_GAME/PIC1.PNG), cropped cleanly to (w x h)
 * RGBA8. Falls back to clean-room procedural Armored Core art if game files are
 * not mounted yet. Zero copyrighted assets are bundled in the binary. */
void render_hero_ac_card_art(HeroAcArtKind kind,
                             int w, int h,
                             std::vector<uint8_t>& out_rgba,
                             const std::string& gamedata_root = {});

/* Render a 4x4 supersampled anti-aliased white-on-transparent Armored Core "V"
 * chevron texture (tinted dynamically at draw time via acv_ui_image). */
void render_v_chevron_rgba8(int w, int h, std::vector<uint8_t>& out_rgba);

} // namespace acv

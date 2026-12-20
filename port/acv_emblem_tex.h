#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace acv {

enum class HeroAcArtKind : int {
    AcvHeadBust = 0,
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
 * chevron texture (fallback when game files are not mounted yet). */
void render_v_chevron_rgba8(int w, int h, std::vector<uint8_t>& out_rgba);

/* Load the official Armored Core V logo ("V + ARMORED CORE" or standalone "V")
 * at runtime from the player's own mounted ACV game files
 * (USRDIR/lang/<lang>/nowload/tex/04_t.bnd with ICON0.PNG fallback), keyed
 * cleanly to white-on-transparent RGBA8 for tinting at draw time.
 * Zero copyrighted assets are bundled in the binary or repository. */
bool load_official_acv_logo_rgba8(bool v_only,
                                  int& out_w, int& out_h,
                                  std::vector<uint8_t>& out_rgba,
                                  const std::string& gamedata_root = {},
                                  const std::string& app_dir = {});

/* Load the official Armored Core: Verdict Day logo from the player's own BLUS31194
 * disc dump or 01.02 update (PS3_GAME/ICON0.PNG / dev_hdd0/game/BLUS31194/ICON0.PNG),
 * cleanly color-keyed over transparency with its 1px PS3 border stripped. */
bool load_official_acvd_logo_rgba8(int& out_w, int& out_h,
                                   std::vector<uint8_t>& out_rgba,
                                   const std::string& acvd_gamedata_root = {},
                                   const std::string& app_dir = {});

} // namespace acv

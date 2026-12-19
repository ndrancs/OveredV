#pragma once

#include "acv_ac_loadout.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace acv {

/* GPU-ready interleaved vertex (56 bytes) in ACV world space (+Y up, -Z forward). */
struct AcVertex {
    float pos[3];
    float normal[3];
    float tangent[4]; /* xyz = tangent, w = handedness (+1 / -1) */
    float uv[2];
    float uv1[2];     /* second UV channel for ACV g_Decal atlas */
};
static_assert(sizeof(AcVertex) == 56, "AcVertex must be tightly packed 56 bytes");

struct AcTextureRgba {
    uint32_t             width  = 0;
    uint32_t             height = 0;
    std::vector<uint8_t> rgba; /* width * height * 4 */
};

struct AcMaterial {
    int32_t                 diffuse_tex = -1;
    int32_t                 mask_tex    = -1; /* *_c paint zone mask */
    int32_t                 normal_tex  = -1; /* *_n tangent-space normal map */
    int32_t                 spec_tex    = -1; /* *_s specular map */
    int32_t                 decal_tex   = -1; /* baked premultiplied RGBA8 g_Decal atlas */
    std::array<uint32_t, 6> paint_rgba  = {
        0x808080FFu, 0x808080FFu, 0xFFFFFFFFu,
        0x808080FFu, 0xFFFFFFFFu, 0xE67822FFu
    };
    uint32_t extra_rgba  = 0x808080FFu; /* zone 0 extra color (Head) */
    bool     is_emissive = false;       /* ACParts_phong visor/eye optics */
};

struct AcSubmesh {
    uint32_t vertex_offset  = 0;
    uint32_t vertex_count   = 0;
    uint32_t index_offset   = 0;
    uint32_t index_count    = 0;
    uint32_t material_index = 0;
};

struct AcRenderScene {
    std::string                fingerprint;
    std::string                ac_name;
    std::vector<AcVertex>      vertices;
    std::vector<uint32_t>      indices;
    std::vector<AcSubmesh>     submeshes;
    std::vector<AcMaterial>    materials;
    std::vector<AcTextureRgba> textures;

    float full_bb_min[3] = { -1.5f, 0.0f, -1.5f };
    float full_bb_max[3] = {  1.5f, 6.0f,  1.5f };
    float bust_bb_min[3] = { -1.2f, 3.8f, -1.2f };
    float bust_bb_max[3] = {  1.2f, 5.8f,  1.2f };
    float head_center[3] = {  0.0f, 5.2f, -0.4f };
    float head_radius    = 0.7f;
    bool  has_bust_bb    = false;

    bool valid() const { return !vertices.empty() && !indices.empty() && !submeshes.empty(); }
};

/* ---- Low-level clean-room decoders (exposed for unit tests) ---- */

/* Clean-room RFC 1951 raw deflate decompression (no zlib/gzip header). */
bool inflate_raw(const uint8_t* src, size_t src_len, std::vector<uint8_t>* out,
                 size_t max_out = 32u * 1024u * 1024u, std::string* err = nullptr);

/* Clean-room RFC 1950 zlib stream decompression (2-byte zlib header + raw deflate). */
bool inflate_zlib(const uint8_t* src, size_t src_len, std::vector<uint8_t>* out,
                  size_t max_out = 32u * 1024u * 1024u, std::string* err = nullptr);

/* Decompress FromSoftware DCX archive (supports both DFLT and PS3 EDGE/EgdT). */
bool decompress_dcx(const uint8_t* src, size_t src_len, std::vector<uint8_t>* out,
                    std::string* err = nullptr);

/* Extract the primary non-LOD .flv payload from a BND3 archive. */
bool extract_bnd3_primary_flver(const uint8_t* bnd, size_t bnd_len,
                                std::vector<uint8_t>* flver_out,
                                std::string* err = nullptr);

/* Decode Sony PS3 EdgeGeom compressed index block into raw triangle vertex indices. */
bool decompress_edge_index_chunk(const uint8_t* blob, size_t blob_len,
                                 uint32_t num_indices,
                                 std::vector<uint16_t>* out_indices,
                                 std::string* err = nullptr);

/* Decode a BC1 (DXT1, fmt=0) or BC3 (DXT5, fmt=5) mip-0 image into RGBA8. */
bool decode_dxt_rgba8(const uint8_t* src, size_t src_len, uint32_t width, uint32_t height,
                      bool is_dxt5, std::vector<uint8_t>* rgba_out);

/* Parse a PS3 TPF container into named RGBA8 textures (auto-downscaled to <= max_dim). */
struct TpfNamedTexture {
    std::string   stem_lower;
    AcTextureRgba image;
};
bool parse_tpf_textures(const uint8_t* tpf, size_t tpf_len, uint32_t max_dim,
                        std::vector<TpfNamedTexture>* out, std::string* err = nullptr);

/* Rasterize an ACV emblem blob (0x70C bytes from GPROG.DAT) onto a transparent
 * premultiplied RGBA8 image using USRDIR/image/emblem_piece/ and image/emblem/.
 * Returns true if at least one layer rendered. */
bool rasterize_decal_emblem_rgba8(const std::filesystem::path& usrdir,
                                  const uint8_t* emblem_blob, size_t emblem_bytes,
                                  uint32_t size_px, AcTextureRgba* out_premul);

/* Assemble a complete 3D AC render scene from local disc USRDIR + equipped loadout. */
bool assemble_ac_render_scene(const std::filesystem::path& usrdir,
                              const AcEquippedLoadout& loadout,
                              AcRenderScene* out,
                              std::string* err = nullptr);

} /* namespace acv */

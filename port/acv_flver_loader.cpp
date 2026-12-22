#include "acv_flver_loader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <unordered_map>

namespace fs = std::filesystem;

namespace acv {
namespace {

constexpr size_t   kMaxDecompBytes = 32u * 1024u * 1024u;
constexpr uint32_t kMaxVertsMesh   = 250000u;
constexpr uint32_t kMaxIdxMesh     = 750000u;
constexpr uint32_t kMaxSceneVerts  = 1000000u;
constexpr uint32_t kMaxSceneIdx    = 3000000u;
constexpr uint32_t kMaxTexDimRaw   = 4096u;
constexpr uint32_t kMaxTexDimGpu   = 2048u;

uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}
int16_t be16s(const uint8_t* p) {
    return static_cast<int16_t>(be16(p));
}
uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}
int32_t be32s(const uint8_t* p) {
    return static_cast<int32_t>(be32(p));
}
float bef32(const uint8_t* p) {
    const uint32_t u = be32(p);
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(f));
    return std::isfinite(f) ? f : 0.0f;
}
uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string read_cstr_bounded(const uint8_t* base, size_t size, size_t off, size_t max_len = 512u) {
    if (off >= size) return {};
    const size_t limit = std::min(size - off, max_len);
    size_t len = 0;
    while (len < limit && base[off + len] != 0u) ++len;
    return std::string(reinterpret_cast<const char*>(base + off), len);
}

std::string stem_lower_from_path(const std::string& raw) {
    size_t slash = raw.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? raw : raw.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos) base.erase(dot);
    return to_lower_ascii(std::move(base));
}

bool read_file_bytes(const fs::path& p, std::vector<uint8_t>* out, size_t max_sz = kMaxDecompBytes) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto sz = f.tellg();
    if (sz <= 0 || static_cast<size_t>(sz) > max_sz) return false;
    out->resize(static_cast<size_t>(sz));
    f.seekg(0);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out->data()), sz));
}

/* =========================================================================
 * Clean-room RFC 1951 DEFLATE Inflater (zero external dependencies)
 * ========================================================================= */
struct BitReaderLsb {
    const uint8_t* data = nullptr;
    size_t         len  = 0;
    size_t         pos  = 0;
    uint64_t       buf  = 0;
    int            bits = 0;

    bool ensure(int n) {
        while (bits < n) {
            if (pos >= len) return false;
            buf |= static_cast<uint64_t>(data[pos++]) << bits;
            bits += 8;
        }
        return true;
    }
    bool read_bits(int n, uint32_t* out) {
        if (n == 0) { *out = 0; return true; }
        if (!ensure(n)) return false;
        *out = static_cast<uint32_t>(buf & ((1ull << n) - 1ull));
        buf >>= n;
        bits -= n;
        return true;
    }
    void align_byte() {
        const int drop = bits & 7;
        buf >>= drop;
        bits -= drop;
    }
    bool read_bytes_aligned(uint8_t* dst, size_t n) {
        align_byte();
        /* Drain any whole bytes already buffered in `buf`. */
        while (n > 0 && bits >= 8) {
            *dst++ = static_cast<uint8_t>(buf & 0xFFu);
            buf >>= 8;
            bits -= 8;
            --n;
        }
        if (n > len - pos) return false;
        if (n > 0) {
            std::memcpy(dst, data + pos, n);
            pos += n;
        }
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    static constexpr int kMaxSyms = 288;
    std::array<uint16_t, kMaxBits + 1> count{};
    std::array<uint16_t, kMaxSyms>     symbol{};
    int                                max_len = 0;

    bool build(const uint8_t* lengths, int num_syms) {
        if (num_syms <= 0 || num_syms > kMaxSyms) return false;
        count.fill(0);
        max_len = 0;
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            ++count[lengths[i]];
            if (lengths[i] > max_len) max_len = lengths[i];
        }
        if (count[0] == static_cast<uint16_t>(num_syms)) {
            /* Degenerate empty tree (allowed for unused distance table in RFC 1951). */
            return true;
        }

        /* Check Kraft inequality (reject oversubscribed trees). */
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= static_cast<int>(count[len]);
            if (left < 0) return false;
        }

        std::array<uint16_t, kMaxBits + 1> offs{};
        uint16_t acc = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            offs[len] = acc;
            acc = static_cast<uint16_t>(acc + count[len]);
        }
        for (int s = 0; s < num_syms; ++s) {
            if (lengths[s] != 0u) {
                symbol[offs[lengths[s]]++] = static_cast<uint16_t>(s);
            }
        }
        return true;
    }

    bool decode(BitReaderLsb& br, uint16_t* out_sym) const {
        if (max_len == 0) return false;
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= max_len; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, &bit)) return false;
            code |= static_cast<int>(bit);
            const int cnt = static_cast<int>(count[len]);
            if (code - cnt < first) {
                *out_sym = symbol[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }
};

bool inflate_huffman_block(BitReaderLsb& br, const HuffTable& lit_tab, const HuffTable& dist_tab,
                           std::vector<uint8_t>* out, size_t max_out, std::string* err) {
    static constexpr uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
        35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
        3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static constexpr uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,
        257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,
        7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };

    for (;;) {
        uint16_t sym = 0;
        if (!lit_tab.decode(br, &sym)) {
            if (err) *err = "inflate: invalid literal/length symbol";
            return false;
        }
        if (sym < 256u) {
            if (out->size() >= max_out) {
                if (err) *err = "inflate: output limit exceeded";
                return false;
            }
            out->push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256u) {
            return true;
        } else if (sym <= 285u) {
            const size_t lidx = static_cast<size_t>(sym - 257u);
            uint32_t extra = 0;
            if (!br.read_bits(kLenExtra[lidx], &extra)) {
                if (err) *err = "inflate: truncated length extra bits";
                return false;
            }
            const size_t length = static_cast<size_t>(kLenBase[lidx]) + extra;

            uint16_t dsym = 0;
            if (!dist_tab.decode(br, &dsym) || dsym >= 30u) {
                if (err) *err = "inflate: invalid distance symbol";
                return false;
            }
            uint32_t dextra = 0;
            if (!br.read_bits(kDistExtra[dsym], &dextra)) {
                if (err) *err = "inflate: truncated distance extra bits";
                return false;
            }
            const size_t dist = static_cast<size_t>(kDistBase[dsym]) + dextra;
            if (dist == 0u || dist > out->size()) {
                if (err) *err = "inflate: distance before start of output";
                return false;
            }
            if (out->size() + length > max_out) {
                if (err) *err = "inflate: output limit exceeded on match";
                return false;
            }
            const size_t start = out->size() - dist;
            out->reserve(out->size() + length);
            for (size_t i = 0; i < length; ++i) {
                out->push_back((*out)[start + i]);
            }
        } else {
            if (err) *err = "inflate: reserved literal/length code";
            return false;
        }
    }
}

/* =========================================================================
 * 4x4 Matrix Helpers (row-major storage, column-vector transform M * v)
 * ========================================================================= */
struct Mat4 {
    float m[4][4];
};

Mat4 mat4_identity() {
    Mat4 r{};
    r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1.0f;
    return r;
}

Mat4 mat4_mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += a.m[i][k] * b.m[k][j];
            r.m[i][j] = s;
        }
    }
    return r;
}

Mat4 mat4_trs_yzx(float tx, float ty, float tz,
                  float rx, float ry, float rz,
                  float sx, float sy, float sz) {
    const float cx = std::cos(rx), sx_ = std::sin(rx);
    const float cy = std::cos(ry), sy_ = std::sin(ry);
    const float cz = std::cos(rz), sz_ = std::sin(rz);

    Mat4 Rx = mat4_identity();
    Rx.m[1][1] = cx;  Rx.m[1][2] = -sx_;
    Rx.m[2][1] = sx_; Rx.m[2][2] = cx;

    Mat4 Ry = mat4_identity();
    Ry.m[0][0] = cy;   Ry.m[0][2] = sy_;
    Ry.m[2][0] = -sy_; Ry.m[2][2] = cy;

    Mat4 Rz = mat4_identity();
    Rz.m[0][0] = cz;  Rz.m[0][1] = -sz_;
    Rz.m[1][0] = sz_; Rz.m[1][1] = cz;

    Mat4 S = mat4_identity();
    S.m[0][0] = sx; S.m[1][1] = sy; S.m[2][2] = sz;

    Mat4 T = mat4_identity();
    T.m[0][3] = tx; T.m[1][3] = ty; T.m[2][3] = tz;

    return mat4_mul(T, mat4_mul(Ry, mat4_mul(Rz, mat4_mul(Rx, S))));
}

void xf_point(const Mat4& M, const float p[3], float out[3]) {
    out[0] = M.m[0][0] * p[0] + M.m[0][1] * p[1] + M.m[0][2] * p[2] + M.m[0][3];
    out[1] = M.m[1][0] * p[0] + M.m[1][1] * p[1] + M.m[1][2] * p[2] + M.m[1][3];
    out[2] = M.m[2][0] * p[0] + M.m[2][1] * p[1] + M.m[2][2] * p[2] + M.m[2][3];
}

void xf_vec3_norm(const Mat4& M, const float v[3], float out[3]) {
    float x = M.m[0][0] * v[0] + M.m[0][1] * v[1] + M.m[0][2] * v[2];
    float y = M.m[1][0] * v[0] + M.m[1][1] * v[1] + M.m[1][2] * v[2];
    float z = M.m[2][0] * v[0] + M.m[2][1] * v[1] + M.m[2][2] * v[2];
    const float len = std::sqrt(x * x + y * y + z * z);
    if (len > 1e-6f) {
        x /= len; y /= len; z /= len;
    } else {
        x = 0.0f; y = 1.0f; z = 0.0f;
    }
    out[0] = x; out[1] = y; out[2] = z;
}

/* =========================================================================
 * Parsed FLVER2 intermediate representation (for socket assembly)
 * ========================================================================= */
struct FlverDummy {
    float   pos[3]      = {0, 0, 0};
    uint8_t tag         = 0;
    int16_t parent_bone = -1;
};

struct FlverBone {
    std::string name;
    float       trans[3] = {0, 0, 0};
    float       rot[3]   = {0, 0, 0};
    float       scale[3] = {1, 1, 1};
    int16_t     parent   = -1;
};

struct FlverMatInfo {
    std::string name;
    std::string diffuse_stem;
    std::string spec_stem;
    std::string normal_stem;
    std::string emission_stem;
    bool        is_emissive = false;
};

struct FlverMeshVert {
    float    pos[3]     = {0, 0, 0};
    float    normal[3]  = {0, 1, 0};
    float    tangent[4] = {1, 0, 0, 1};
    float    uv[2]      = {0, 0};
    float    uv1[2]     = {0, 0};
    bool     has_uv1    = false;
    uint32_t bone_idx   = 0;
};

struct FlverMesh {
    uint32_t                   mat_index = 0;
    uint32_t                   def_bone  = 0;
    std::vector<FlverMeshVert> verts;
    std::vector<uint32_t>      indices; /* triangle list, CCW outward-facing */
};

struct ParsedFlver {
    std::vector<FlverDummy>   dummies;
    std::vector<FlverBone>    bones;
    std::vector<FlverMatInfo> materials;
    std::vector<FlverMesh>    meshes;
};

bool read_edge_faceset_indices(const uint8_t* fd, size_t fd_len,
                               size_t start, size_t icnt_bytes,
                               std::vector<uint32_t>* out, std::string* err) {
    if (start > fd_len || icnt_bytes > fd_len - start) {
        if (err) *err = "FLVER2 Edge faceset out of bounds";
        return false;
    }
    const size_t end = start + icnt_bytes;
    struct Member {
        uint32_t dlen;
        uint32_t doff;
        uint16_t base_idx;
        uint16_t num_idx;
    };
    struct Group {
        int32_t             grp_base;
        std::vector<Member> members;
    };

    std::vector<Group> groups;
    size_t pos = start;
    size_t iter_guard = 0;
    while (pos < end && iter_guard++ < 4096u) {
        if (pos + 16u > fd_len) break;
        const uint16_t cnt      = be16(fd + pos + 0u);
        const uint8_t  has_next = fd[pos + 7u];
        const int32_t  grp_base = be32s(fd + pos + 8u);
        const int32_t  next_off = be32s(fd + pos + 12u);
        pos += 16u;

        Group g;
        g.grp_base = grp_base;
        if (static_cast<size_t>(cnt) * 64u > fd_len - pos) {
            if (err) *err = "FLVER2 Edge member table truncated";
            return false;
        }
        g.members.reserve(cnt);
        for (uint16_t m = 0; m < cnt; ++m) {
            Member mb;
            mb.dlen     = be32(fd + pos + 0u);
            mb.doff     = be32(fd + pos + 4u);
            mb.base_idx = be16(fd + pos + 0x14u);
            mb.num_idx  = be16(fd + pos + 0x3Au);
            g.members.push_back(mb);
            pos += 64u;
        }
        groups.push_back(std::move(g));

        if (!has_next) break;
        if (next_off <= 0 || static_cast<size_t>(next_off) > fd_len - pos) break;
        pos += static_cast<size_t>(next_off);
    }

    std::vector<uint16_t> chunk_idx;
    for (const auto& g : groups) {
        for (const auto& mb : g.members) {
            if (mb.num_idx < 3u) continue;
            if (mb.doff > fd_len - start || mb.dlen > fd_len - start - mb.doff) {
                if (err) *err = "FLVER2 Edge index chunk out of bounds";
                return false;
            }
            chunk_idx.clear();
            if (!decompress_edge_index_chunk(fd + start + mb.doff, mb.dlen, mb.num_idx,
                                             &chunk_idx, err)) {
                return false;
            }
            if (out->size() + chunk_idx.size() > kMaxIdxMesh) {
                if (err) *err = "FLVER2 mesh index count exceeds cap";
                return false;
            }
            for (size_t t = 0; t + 2u < chunk_idx.size(); t += 3u) {
                const int64_t a = static_cast<int64_t>(chunk_idx[t + 0u]) + mb.base_idx + g.grp_base;
                const int64_t b = static_cast<int64_t>(chunk_idx[t + 1u]) + mb.base_idx + g.grp_base;
                const int64_t c = static_cast<int64_t>(chunk_idx[t + 2u]) + mb.base_idx + g.grp_base;
                if (a < 0 || b < 0 || c < 0) continue;
                /* Swap (a, c, b) to standard right-handed CCW outward-facing winding. */
                out->push_back(static_cast<uint32_t>(a));
                out->push_back(static_cast<uint32_t>(c));
                out->push_back(static_cast<uint32_t>(b));
            }
        }
    }
    return true;
}

bool parse_flver2(const uint8_t* fd, size_t fd_len, ParsedFlver* out, std::string* err) {
    if (!fd || !out || fd_len < 0x80u) {
        if (err) *err = "FLVER2 too small";
        return false;
    }
    if (std::memcmp(fd, "FLVER\0", 6) != 0) {
        if (err) *err = "FLVER2 invalid magic";
        return false;
    }
    if (fd[6] != 'B') {
        if (err) *err = "FLVER2 expected big-endian PS3 file";
        return false;
    }

    const uint32_t ver      = be32(fd + 0x08u);
    const uint32_t data_off = be32(fd + 0x0Cu);
    const uint32_t d_cnt    = be32(fd + 0x14u);
    const uint32_t m_cnt    = be32(fd + 0x18u);
    const uint32_t b_cnt    = be32(fd + 0x1Cu);
    const uint32_t mesh_cnt = be32(fd + 0x20u);
    const uint32_t vb_cnt   = be32(fd + 0x24u);
    const uint8_t  vidx_sz  = fd[0x48u];
    const uint32_t fs_cnt   = be32(fd + 0x50u);
    const uint32_t lay_cnt  = be32(fd + 0x54u);
    const uint32_t tex_cnt  = be32(fd + 0x58u);
    (void)ver;

    if (data_off > fd_len || d_cnt > 4096u || m_cnt > 512u || b_cnt > 2048u ||
        mesh_cnt > 512u || vb_cnt > 4096u || fs_cnt > 4096u || lay_cnt > 512u || tex_cnt > 4096u) {
        if (err) *err = "FLVER2 header counts out of bounds";
        return false;
    }

    const size_t d_off   = 0x80u;
    const size_t m_off   = d_off   + static_cast<size_t>(d_cnt)    * 64u;
    const size_t b_off   = m_off   + static_cast<size_t>(m_cnt)    * 32u;
    const size_t ms_off  = b_off   + static_cast<size_t>(b_cnt)    * 128u;
    const size_t fs_off  = ms_off  + static_cast<size_t>(mesh_cnt) * 48u;
    const size_t vb_off  = fs_off  + static_cast<size_t>(fs_cnt)   * 32u;
    const size_t lay_off = vb_off  + static_cast<size_t>(vb_cnt)   * 32u;
    const size_t tex_off = lay_off + static_cast<size_t>(lay_cnt)  * 16u;
    const size_t tex_end = tex_off + static_cast<size_t>(tex_cnt)  * 32u;
    if (tex_end > fd_len) {
        if (err) *err = "FLVER2 tables extend past EOF";
        return false;
    }

    /* 1. Dummies (64B) */
    out->dummies.resize(d_cnt);
    for (uint32_t i = 0; i < d_cnt; ++i) {
        const uint8_t* p = fd + d_off + static_cast<size_t>(i) * 64u;
        out->dummies[i].pos[0]      = bef32(p + 0u);
        out->dummies[i].pos[1]      = bef32(p + 4u);
        out->dummies[i].pos[2]      = bef32(p + 8u);
        out->dummies[i].tag         = p[0x0Cu];
        out->dummies[i].parent_bone = be16s(p + 0x1Eu);
    }

    /* 2. Textures (32B) */
    struct RawTex { std::string type; std::string stem; };
    std::vector<RawTex> raw_tex(tex_cnt);
    for (uint32_t i = 0; i < tex_cnt; ++i) {
        const uint8_t* p = fd + tex_off + static_cast<size_t>(i) * 32u;
        const uint32_t poff = be32(p + 0u);
        const uint32_t toff = be32(p + 4u);
        raw_tex[i].stem = stem_lower_from_path(read_cstr_bounded(fd, fd_len, poff));
        raw_tex[i].type = to_lower_ascii(read_cstr_bounded(fd, fd_len, toff));
    }

    /* 3. Materials (32B) */
    out->materials.resize(m_cnt);
    for (uint32_t i = 0; i < m_cnt; ++i) {
        const uint8_t* p = fd + m_off + static_cast<size_t>(i) * 32u;
        const uint32_t name_off = be32(p + 0u);
        const uint32_t mtd_off  = be32(p + 4u);
        const uint32_t mt_cnt   = be32(p + 8u);
        const uint32_t mt_idx   = be32(p + 12u);
        out->materials[i].name = to_lower_ascii(read_cstr_bounded(fd, fd_len, name_off));
        const std::string mtd = to_lower_ascii(read_cstr_bounded(fd, fd_len, mtd_off));
        out->materials[i].is_emissive = (mtd.find("phong") != std::string::npos);

        for (uint32_t t = 0; t < mt_cnt; ++t) {
            const uint32_t ti = mt_idx + t;
            if (ti >= tex_cnt) break;
            if (raw_tex[ti].stem.empty()) continue;
            if (raw_tex[ti].type.find("diffuse") != std::string::npos) {
                out->materials[i].diffuse_stem = raw_tex[ti].stem;
            } else if (raw_tex[ti].type.find("specular") != std::string::npos) {
                out->materials[i].spec_stem = raw_tex[ti].stem;
            } else if (raw_tex[ti].type.find("bump") != std::string::npos ||
                       raw_tex[ti].type.find("normal") != std::string::npos) {
                out->materials[i].normal_stem = raw_tex[ti].stem;
            } else if (raw_tex[ti].type.find("emission") != std::string::npos) {
                out->materials[i].emission_stem = raw_tex[ti].stem;
                out->materials[i].is_emissive = true;
            }
        }
    }

    /* 4. Bones (128B) */
    out->bones.resize(b_cnt);
    for (uint32_t i = 0; i < b_cnt; ++i) {
        const uint8_t* p = fd + b_off + static_cast<size_t>(i) * 128u;
        out->bones[i].trans[0] = bef32(p + 0u);
        out->bones[i].trans[1] = bef32(p + 4u);
        out->bones[i].trans[2] = bef32(p + 8u);
        out->bones[i].name     = read_cstr_bounded(fd, fd_len, be32(p + 12u));
        out->bones[i].rot[0]   = bef32(p + 16u);
        out->bones[i].rot[1]   = bef32(p + 20u);
        out->bones[i].rot[2]   = bef32(p + 24u);
        out->bones[i].parent   = be16s(p + 28u);
        out->bones[i].scale[0] = bef32(p + 32u);
        out->bones[i].scale[1] = bef32(p + 36u);
        out->bones[i].scale[2] = bef32(p + 40u);
    }

    /* 5. Buffer Layouts (16B header + N * 20B members) */
    struct LayoutMem { uint32_t off; uint32_t type; uint32_t sem; uint32_t idx; };
    std::vector<std::vector<LayoutMem>> layouts(lay_cnt);
    for (uint32_t i = 0; i < lay_cnt; ++i) {
        const uint8_t* p = fd + lay_off + static_cast<size_t>(i) * 16u;
        const uint32_t mcnt = be32(p + 0u);
        const uint32_t moff = be32(p + 12u);
        if (mcnt > 64u || moff > fd_len || static_cast<size_t>(mcnt) * 20u > fd_len - moff) {
            continue;
        }
        layouts[i].reserve(mcnt);
        for (uint32_t j = 0; j < mcnt; ++j) {
            const uint8_t* mp = fd + moff + static_cast<size_t>(j) * 20u;
            LayoutMem lm;
            lm.off  = be32(mp + 4u);
            lm.type = be32(mp + 8u);
            lm.sem  = be32(mp + 12u);
            lm.idx  = be32(mp + 16u);
            layouts[i].push_back(lm);
        }
    }

    /* 6. Meshes (48B each) */
    out->meshes.reserve(mesh_cnt);
    for (uint32_t mi = 0; mi < mesh_cnt; ++mi) {
        const uint8_t* mp = fd + ms_off + static_cast<size_t>(mi) * 48u;
        const uint32_t mat_i    = be32(mp + 4u);
        const uint32_t def_bone = be32(mp + 16u);
        const uint32_t mb_cnt   = be32(mp + 20u);
        const uint32_t mb_off   = be32(mp + 28u);
        const uint32_t mfs_cnt  = be32(mp + 32u);
        const uint32_t mfs_off  = be32(mp + 36u);
        const uint32_t mvb_cnt  = be32(mp + 40u);
        const uint32_t mvb_off  = be32(mp + 44u);

        if (mfs_cnt == 0u || mvb_cnt == 0u || mfs_cnt > 128u || mvb_cnt > 16u) continue;
        if (mfs_off > fd_len || static_cast<size_t>(mfs_cnt) * 4u > fd_len - mfs_off) continue;
        if (mvb_off > fd_len || static_cast<size_t>(mvb_cnt) * 4u > fd_len - mvb_off) continue;

        std::vector<uint32_t> mbones;
        if (mb_cnt > 0u && mb_cnt <= 2048u && mb_off <= fd_len &&
            static_cast<size_t>(mb_cnt) * 4u <= fd_len - mb_off) {
            mbones.resize(mb_cnt);
            for (uint32_t k = 0; k < mb_cnt; ++k) mbones[k] = be32(fd + mb_off + k * 4u);
        }

        /* Locate primary vertex buffers (Position + Attributes). */
        uint32_t vcnt = 0;
        struct VbBind {
            uint32_t stride;
            uint32_t vcount;
            uint32_t lay_idx;
            size_t   abs_off;
        };
        std::vector<VbBind> vbs;
        for (uint32_t k = 0; k < mvb_cnt; ++k) {
            const uint32_t vbi = be32(fd + mvb_off + k * 4u);
            if (vbi >= vb_cnt) continue;
            const uint8_t* vp = fd + vb_off + static_cast<size_t>(vbi) * 32u;
            const uint32_t bidx   = be32(vp + 0u);
            const uint32_t lidx   = be32(vp + 4u);
            const uint32_t stride = be32(vp + 8u);
            const uint32_t cnt    = be32(vp + 12u);
            const uint32_t boff   = be32(vp + 28u);
            /* Skip Edge auxiliary 1-byte buffers (buf_idx high flags 0x60000000). */
            if ((bidx & 0xF0000000u) != 0u || stride < 4u || cnt == 0u || cnt > kMaxVertsMesh) {
                continue;
            }
            if (lidx >= lay_cnt) continue;
            const size_t abs_off = static_cast<size_t>(data_off) + static_cast<size_t>(boff);
            const size_t bytes   = static_cast<size_t>(cnt) * static_cast<size_t>(stride);
            if (abs_off > fd_len || bytes > fd_len - abs_off) continue;
            if (vcnt == 0u) vcnt = cnt;
            vbs.push_back(VbBind{stride, cnt, lidx, abs_off});
        }
        if (vcnt == 0u || vbs.empty()) continue;

        FlverMesh mesh;
        mesh.mat_index = (mat_i < m_cnt) ? mat_i : 0u;
        mesh.def_bone  = def_bone;
        mesh.verts.resize(vcnt);
        for (uint32_t v = 0; v < vcnt; ++v) {
            mesh.verts[v].bone_idx = def_bone;
        }

        for (const auto& vb : vbs) {
            const uint32_t n = std::min(vcnt, vb.vcount);
            for (const auto& lm : layouts[vb.lay_idx]) {
                if (lm.sem == 0u && lm.type == 2u && lm.off <= vb.stride && 12u <= vb.stride - lm.off) {
                    /* Position Float3 */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].pos[0] = bef32(p + 0u);
                        mesh.verts[v].pos[1] = bef32(p + 4u);
                        mesh.verts[v].pos[2] = bef32(p + 8u);
                    }
                } else if (lm.sem == 3u && lm.type == 16u && lm.off <= vb.stride && 4u <= vb.stride - lm.off) {
                    /* Normal Byte4B (xyz = (b-127)/127, w = mesh-local bone index) */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].normal[0] = (static_cast<float>(p[0]) - 127.0f) / 127.0f;
                        mesh.verts[v].normal[1] = (static_cast<float>(p[1]) - 127.0f) / 127.0f;
                        mesh.verts[v].normal[2] = (static_cast<float>(p[2]) - 127.0f) / 127.0f;
                        const uint32_t bi = p[3];
                        mesh.verts[v].bone_idx = (bi < mbones.size()) ? mbones[bi] : def_bone;
                    }
                } else if (lm.sem == 6u && lm.idx == 0u && lm.type == 16u && lm.off <= vb.stride && 4u <= vb.stride - lm.off) {
                    /* Tangent Byte4B */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].tangent[0] = (static_cast<float>(p[0]) - 127.0f) / 127.0f;
                        mesh.verts[v].tangent[1] = (static_cast<float>(p[1]) - 127.0f) / 127.0f;
                        mesh.verts[v].tangent[2] = (static_cast<float>(p[2]) - 127.0f) / 127.0f;
                        mesh.verts[v].tangent[3] = (p[3] < 127u) ? -1.0f : 1.0f;
                    }
                } else if (lm.sem == 5u && lm.idx == 0u &&
                           lm.type == 22u && lm.off <= vb.stride && 8u <= vb.stride - lm.off) {
                    /* UVPair Short4: first pair = UV0 (diffuse/mask), second pair = UV1 (g_Decal atlas). */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].uv[0]   = static_cast<float>(be16s(p + 0u)) / 2048.0f;
                        mesh.verts[v].uv[1]   = static_cast<float>(be16s(p + 2u)) / 2048.0f;
                        mesh.verts[v].uv1[0]  = static_cast<float>(be16s(p + 4u)) / 2048.0f;
                        mesh.verts[v].uv1[1]  = static_cast<float>(be16s(p + 6u)) / 2048.0f;
                        mesh.verts[v].has_uv1 = true;
                    }
                } else if (lm.sem == 5u && lm.idx == 0u &&
                           (lm.type == 21u || lm.type == 22u) && lm.off <= vb.stride && 4u <= vb.stride - lm.off) {
                    /* UV Short2 */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].uv[0] = static_cast<float>(be16s(p + 0u)) / 2048.0f;
                        mesh.verts[v].uv[1] = static_cast<float>(be16s(p + 2u)) / 2048.0f;
                    }
                } else if (lm.sem == 5u && lm.idx == 0u && lm.type == 1u && lm.off <= vb.stride && 8u <= vb.stride - lm.off) {
                    /* UV Float2 */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].uv[0] = bef32(p + 0u);
                        mesh.verts[v].uv[1] = bef32(p + 4u);
                    }
                } else if (lm.sem == 5u && lm.idx == 1u &&
                           (lm.type == 21u || lm.type == 22u) && lm.off <= vb.stride && 4u <= vb.stride - lm.off) {
                    /* Separate UV1 Short2 */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].uv1[0]  = static_cast<float>(be16s(p + 0u)) / 2048.0f;
                        mesh.verts[v].uv1[1]  = static_cast<float>(be16s(p + 2u)) / 2048.0f;
                        mesh.verts[v].has_uv1 = true;
                    }
                } else if (lm.sem == 5u && lm.idx == 1u && lm.type == 1u && lm.off <= vb.stride && 8u <= vb.stride - lm.off) {
                    /* Separate UV1 Float2 */
                    for (uint32_t v = 0; v < n; ++v) {
                        const uint8_t* p = fd + vb.abs_off + static_cast<size_t>(v) * vb.stride + lm.off;
                        mesh.verts[v].uv1[0]  = bef32(p + 0u);
                        mesh.verts[v].uv1[1]  = bef32(p + 4u);
                        mesh.verts[v].has_uv1 = true;
                    }
                }
            }
        }
        for (auto& mv : mesh.verts) {
            if (!mv.has_uv1) {
                mv.uv1[0] = mv.uv[0];
                mv.uv1[1] = mv.uv[1];
            }
        }

        /* Collect primary LOD0 non-motion-blur facesets (fallback: any non-motion-blur). */
        auto collect_facesets = [&](bool lod0_only) {
            for (uint32_t k = 0; k < mfs_cnt; ++k) {
                const uint32_t fsi = be32(fd + mfs_off + k * 4u);
                if (fsi >= fs_cnt) continue;
                const uint8_t* fp = fd + fs_off + static_cast<size_t>(fsi) * 32u;
                const uint32_t flags  = be32(fp + 0u);
                const uint8_t  tstrip = fp[4u];
                const uint32_t icnt   = be32(fp + 8u);
                const uint32_t ioff   = be32(fp + 12u);
                uint32_t       ibits  = be32(fp + 24u);
                if (ibits == 0u) ibits = vidx_sz;

                if ((flags & 0x80000000u) != 0u) continue; /* MotionBlur duplicate */
                if (lod0_only && (flags & 0x0F000000u) != 0u) continue; /* LOD1/LOD2 */
                if (lod0_only && (flags & 0x00000003u) != 0u) continue; /* standard LOD bits */

                const size_t abs_off = static_cast<size_t>(data_off) + static_cast<size_t>(ioff);
                if (abs_off > fd_len) continue;

                if ((flags & 0x40000000u) != 0u || ibits == 8u) {
                    const size_t before_sz = mesh.indices.size();
                    if (!read_edge_faceset_indices(fd, fd_len, abs_off, icnt, &mesh.indices, err)) {
                        mesh.indices.resize(before_sz);
                    }
                } else if (ibits == 16u || ibits == 32u) {
                    const size_t elem = ibits / 8u;
                    if (icnt > kMaxIdxMesh || static_cast<size_t>(icnt) * elem > fd_len - abs_off) continue;
                    auto get_i = [&](uint32_t idx) -> uint32_t {
                        return (elem == 2u) ? be16(fd + abs_off + idx * 2u) : be32(fd + abs_off + idx * 4u);
                    };
                    if (!tstrip) {
                        for (uint32_t t = 0; t + 2u < icnt; t += 3u) {
                            if (mesh.indices.size() + 3u > kMaxIdxMesh) break;
                            mesh.indices.push_back(get_i(t));
                            mesh.indices.push_back(get_i(t + 2u));
                            mesh.indices.push_back(get_i(t + 1u));
                        }
                    } else {
                        const uint32_t restart = (elem == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
                        bool flip = false;
                        for (uint32_t t = 0; t + 2u < icnt; ++t) {
                            const uint32_t a = get_i(t), b = get_i(t + 1u), c = get_i(t + 2u);
                            if (a == restart || b == restart || c == restart) {
                                flip = false;
                                continue;
                            }
                            if (a != b && b != c && c != a) {
                                if (mesh.indices.size() + 3u > kMaxIdxMesh) break;
                                if (!flip) {
                                    mesh.indices.push_back(a);
                                    mesh.indices.push_back(c);
                                    mesh.indices.push_back(b);
                                } else {
                                    mesh.indices.push_back(a);
                                    mesh.indices.push_back(b);
                                    mesh.indices.push_back(c);
                                }
                            }
                            flip = !flip;
                        }
                    }
                }
            }
        };

        collect_facesets(true);
        if (mesh.indices.empty()) collect_facesets(false);

        /* Drop any triangle referencing an out-of-range vertex index. */
        std::vector<uint32_t> clean;
        clean.reserve(mesh.indices.size());
        for (size_t t = 0; t + 2u < mesh.indices.size(); t += 3u) {
            const uint32_t a = mesh.indices[t + 0u];
            const uint32_t b = mesh.indices[t + 1u];
            const uint32_t c = mesh.indices[t + 2u];
            if (a < vcnt && b < vcnt && c < vcnt && a != b && b != c && c != a) {
                clean.push_back(a);
                clean.push_back(b);
                clean.push_back(c);
            }
        }
        mesh.indices.swap(clean);
        if (!mesh.indices.empty()) {
            out->meshes.push_back(std::move(mesh));
        }
    }

    return !out->meshes.empty();
}

void compute_bone_world_matrices(const std::vector<FlverBone>& bones,
                                 const float part_offset[3],
                                 const std::unordered_map<size_t, std::array<float, 3>>& root_overrides,
                                 const std::unordered_map<size_t, std::array<float, 3>>& rot_deltas,
                                 const Mat4* root_parent_mat,
                                 std::vector<Mat4>* out_world) {
    const size_t n = bones.size();
    out_world->assign(n, mat4_identity());
    std::vector<uint8_t> state(n, 0u); /* 0 = unvisited, 1 = visiting, 2 = done */

    auto eval = [&](auto&& self, size_t i) -> void {
        if (i >= n || state[i] == 2u) return;
        if (state[i] == 1u) {
            /* Cycle guard on corrupted skeletons */
            (*out_world)[i] = mat4_identity();
            state[i] = 2u;
            return;
        }
        state[i] = 1u;
        const auto& b = bones[i];
        float tx = b.trans[0], ty = b.trans[1], tz = b.trans[2];
        float rx = b.rot[0],   ry = b.rot[1],   rz = b.rot[2];
        const auto ov = root_overrides.find(i);
        if (ov != root_overrides.end()) {
            tx = ov->second[0];
            ty = ov->second[1];
            tz = ov->second[2];
        } else if (b.parent < 0 && part_offset && !root_parent_mat) {
            tx += part_offset[0];
            ty += part_offset[1];
            tz += part_offset[2];
        }
        const auto rd = rot_deltas.find(i);
        if (rd != rot_deltas.end()) {
            rx += rd->second[0];
            ry += rd->second[1];
            rz += rd->second[2];
        }
        const Mat4 local = mat4_trs_yzx(tx, ty, tz, rx, ry, rz,
                                        b.scale[0], b.scale[1], b.scale[2]);
        if (b.parent >= 0 && static_cast<size_t>(b.parent) < n) {
            self(self, static_cast<size_t>(b.parent));
            (*out_world)[i] = mat4_mul((*out_world)[static_cast<size_t>(b.parent)], local);
        } else if (root_parent_mat) {
            (*out_world)[i] = mat4_mul(*root_parent_mat, local);
        } else {
            (*out_world)[i] = local;
        }
        state[i] = 2u;
    };

    for (size_t i = 0; i < n; ++i) eval(eval, i);
}

bool find_dummy_world_mat(const ParsedFlver& flv, const std::vector<Mat4>& bone_world,
                          uint8_t tag, Mat4* out_mat) {
    for (const auto& d : flv.dummies) {
        if (d.tag != tag) continue;
        Mat4 local = mat4_identity();
        local.m[0][3] = d.pos[0];
        local.m[1][3] = d.pos[1];
        local.m[2][3] = d.pos[2];
        if (d.parent_bone >= 0 && static_cast<size_t>(d.parent_bone) < bone_world.size()) {
            *out_mat = mat4_mul(bone_world[static_cast<size_t>(d.parent_bone)], local);
        } else {
            *out_mat = local;
        }
        return true;
    }
    return false;
}

bool find_dummy_world_pos(const ParsedFlver& flv, const std::vector<Mat4>& bone_world,
                          uint8_t tag, float out[3]) {
    for (const auto& d : flv.dummies) {
        if (d.tag != tag) continue;
        if (d.parent_bone >= 0 && static_cast<size_t>(d.parent_bone) < bone_world.size()) {
            xf_point(bone_world[static_cast<size_t>(d.parent_bone)], d.pos, out);
        } else {
            out[0] = d.pos[0]; out[1] = d.pos[1]; out[2] = d.pos[2];
        }
        return true;
    }
    return false;
}

int find_bone_by_name(const ParsedFlver& flv, const char* name) {
    for (size_t i = 0; i < flv.bones.size(); ++i) {
        if (flv.bones[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

void downscale_half_rgba8(AcTextureRgba* img) {
    if (!img || img->width < 2u || img->height < 2u) return;
    const uint32_t nw = std::max(1u, img->width / 2u);
    const uint32_t nh = std::max(1u, img->height / 2u);
    std::vector<uint8_t> dst(static_cast<size_t>(nw) * nh * 4u);
    for (uint32_t y = 0; y < nh; ++y) {
        const uint32_t sy0 = std::min(y * 2u, img->height - 1u);
        const uint32_t sy1 = std::min(y * 2u + 1u, img->height - 1u);
        for (uint32_t x = 0; x < nw; ++x) {
            const uint32_t sx0 = std::min(x * 2u, img->width - 1u);
            const uint32_t sx1 = std::min(x * 2u + 1u, img->width - 1u);
            const uint8_t* p00 = &img->rgba[(static_cast<size_t>(sy0) * img->width + sx0) * 4u];
            const uint8_t* p10 = &img->rgba[(static_cast<size_t>(sy0) * img->width + sx1) * 4u];
            const uint8_t* p01 = &img->rgba[(static_cast<size_t>(sy1) * img->width + sx0) * 4u];
            const uint8_t* p11 = &img->rgba[(static_cast<size_t>(sy1) * img->width + sx1) * 4u];
            uint8_t* out = &dst[(static_cast<size_t>(y) * nw + x) * 4u];
            for (int c = 0; c < 4; ++c) {
                out[c] = static_cast<uint8_t>((static_cast<uint32_t>(p00[c]) + p10[c] + p01[c] + p11[c] + 2u) >> 2);
            }
        }
    }
    img->width = nw;
    img->height = nh;
    img->rgba.swap(dst);
}

void expand_bb(float bb_min[3], float bb_max[3], const float p[3]) {
    for (int k = 0; k < 3; ++k) {
        if (p[k] < bb_min[k]) bb_min[k] = p[k];
        if (p[k] > bb_max[k]) bb_max[k] = p[k];
    }
}

bool load_part_flver_and_tpf(const AcPartAssetPaths& paths, ParsedFlver* flv_out,
                             std::vector<TpfNamedTexture>* tpf_out) {
    std::vector<uint8_t> dcx_bytes, bnd_bytes, flv_bytes;
    if (!read_file_bytes(paths.mesh_bnd_dcx, &dcx_bytes)) return false;
    if (!decompress_dcx(dcx_bytes.data(), dcx_bytes.size(), &bnd_bytes)) return false;
    if (!extract_bnd3_primary_flver(bnd_bytes.data(), bnd_bytes.size(), &flv_bytes)) return false;
    if (!parse_flver2(flv_bytes.data(), flv_bytes.size(), flv_out, nullptr)) return false;

    tpf_out->clear();
    if (!paths.tex_tpf_dcx.empty()) {
        std::vector<uint8_t> tpf_dcx, tpf_raw;
        if (read_file_bytes(paths.tex_tpf_dcx, &tpf_dcx) &&
            decompress_dcx(tpf_dcx.data(), tpf_dcx.size(), &tpf_raw)) {
            parse_tpf_textures(tpf_raw.data(), tpf_raw.size(), kMaxTexDimGpu, tpf_out, nullptr);
        }
        /* ACVD *_gt.tpf.dcx (and weapon *.tpf.dcx) bundles store PS3 float-header diffuse maps
         * (fmt=0x21) alongside standard DXT1 _c/_n/_s maps. Merge any missing texture stems from
         * sibling *.tpf.dcx / *_l.tpf.dcx (standard RGB DXT1/DXT5) so diffuse + masks all bind. */
        auto merge_missing_tpf = [&](const fs::path& fb_path) {
            if (fb_path.empty() || fb_path == paths.tex_tpf_dcx) return;
            std::vector<uint8_t> fb_dcx, fb_raw;
            std::vector<TpfNamedTexture> fb_tpfs;
            if (read_file_bytes(fb_path, &fb_dcx) &&
                decompress_dcx(fb_dcx.data(), fb_dcx.size(), &fb_raw) &&
                parse_tpf_textures(fb_raw.data(), fb_raw.size(), kMaxTexDimGpu, &fb_tpfs, nullptr)) {
                for (auto& ft : fb_tpfs) {
                    bool have = false;
                    for (const auto& cur : *tpf_out) {
                        if (cur.stem_lower == ft.stem_lower) {
                            have = true;
                            break;
                        }
                    }
                    if (!have) {
                        tpf_out->push_back(std::move(ft));
                    }
                }
            }
        };
        const std::string fname = paths.tex_tpf_dcx.filename().string();
        constexpr const char kGtSuffix[]  = "_gt.tpf.dcx";
        constexpr const char kTpfSuffix[] = ".tpf.dcx";
        constexpr size_t kGtLen  = sizeof(kGtSuffix) - 1u;
        constexpr size_t kTpfLen = sizeof(kTpfSuffix) - 1u;
        std::string stem;
        if (fname.size() > kGtLen &&
            fname.compare(fname.size() - kGtLen, kGtLen, kGtSuffix) == 0) {
            stem = fname.substr(0u, fname.size() - kGtLen);
            merge_missing_tpf(paths.tex_tpf_dcx.parent_path() / (stem + ".tpf.dcx"));
            merge_missing_tpf(paths.tex_tpf_dcx.parent_path() / (stem + "_l.tpf.dcx"));
        } else if (fname.size() > kTpfLen &&
                   fname.compare(fname.size() - kTpfLen, kTpfLen, kTpfSuffix) == 0) {
            stem = fname.substr(0u, fname.size() - kTpfLen);
            merge_missing_tpf(paths.tex_tpf_dcx.parent_path() / (stem + "_l.tpf.dcx"));
        }
    }
    return true;
}

/* =========================================================================
 * Self-Contained ACV Decal Emblem Rasterizer & Bind-Pose UV1 Atlas Baker
 * Verified against BLUS30516 func_0043A9E4 / func_003E6F18 / func_01062938
 * and Flver_ACPartsPaint.{vpo,fpo}. Zero external link dependencies.
 * ========================================================================= */

void sample_rgba_bilinear_local(const AcTextureRgba& tex, float u, float v, float out[4]) {
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f || tex.width == 0u || tex.height == 0u) {
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        return;
    }
    const float fx = u * static_cast<float>(tex.width - 1u);
    const float fy = v * static_cast<float>(tex.height - 1u);
    const uint32_t x0 = static_cast<uint32_t>(std::floor(fx));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(fy));
    const uint32_t x1 = std::min(x0 + 1u, tex.width - 1u);
    const uint32_t y1 = std::min(y0 + 1u, tex.height - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const uint8_t* p00 = tex.rgba.data() + (static_cast<size_t>(y0) * tex.width + x0) * 4u;
    const uint8_t* p10 = tex.rgba.data() + (static_cast<size_t>(y0) * tex.width + x1) * 4u;
    const uint8_t* p01 = tex.rgba.data() + (static_cast<size_t>(y1) * tex.width + x0) * 4u;
    const uint8_t* p11 = tex.rgba.data() + (static_cast<size_t>(y1) * tex.width + x1) * 4u;
    for (int c = 0; c < 4; ++c) {
        const float top = static_cast<float>(p00[c]) * (1.0f - tx) + static_cast<float>(p10[c]) * tx;
        const float bot = static_cast<float>(p01[c]) * (1.0f - tx) + static_cast<float>(p11[c]) * tx;
        out[c] = (top * (1.0f - ty) + bot * ty) * (1.0f / 255.0f);
    }
}

void blend_straight_over(uint8_t* dst, float sr, float sg, float sb, float sa) {
    if (sa <= 0.001f) return;
    if (sa > 1.0f) sa = 1.0f;
    const float da = static_cast<float>(dst[3]) * (1.0f / 255.0f);
    const float out_a = sa + da * (1.0f - sa);
    if (out_a <= 1e-5f) return;
    const float dr = static_cast<float>(dst[0]) * (1.0f / 255.0f);
    const float dg = static_cast<float>(dst[1]) * (1.0f / 255.0f);
    const float db = static_cast<float>(dst[2]) * (1.0f / 255.0f);
    const float out_r = (sr * sa + dr * da * (1.0f - sa)) / out_a;
    const float out_g = (sg * sa + dg * da * (1.0f - sa)) / out_a;
    const float out_b = (sb * sa + db * da * (1.0f - sa)) / out_a;
    dst[0] = static_cast<uint8_t>(std::clamp(out_r * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[1] = static_cast<uint8_t>(std::clamp(out_g * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[2] = static_cast<uint8_t>(std::clamp(out_b * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[3] = static_cast<uint8_t>(std::clamp(out_a * 255.0f + 0.5f, 0.0f, 255.0f));
}

bool load_emblem_piece_tpf(const fs::path& usrdir, bool is_preset, uint16_t piece_id,
                           std::unordered_map<uint32_t, AcTextureRgba>* cache,
                           const AcTextureRgba** out_tex) {
    const uint32_t key = (is_preset ? 0x10000u : 0u) | static_cast<uint32_t>(piece_id);
    const auto it = cache->find(key);
    if (it != cache->end()) {
        *out_tex = (it->second.width > 0u) ? &it->second : nullptr;
        return (*out_tex != nullptr);
    }

    char rel[64];
    if (is_preset) {
        std::snprintf(rel, sizeof(rel), "emblem/im%04u.tpf", static_cast<unsigned>(piece_id));
    } else {
        std::snprintf(rel, sizeof(rel), "emblem_piece/piece_%03u.tpf", static_cast<unsigned>(piece_id));
    }

    std::vector<fs::path> img_roots;
    if (const char* hdd0 = std::getenv("PS3_HDD0_ROOT"); hdd0 && hdd0[0]) {
        img_roots.push_back(fs::path(reinterpret_cast<const char8_t*>(hdd0)) / "game" / "BLUS30516" / "USRDIR" / "image");
    }
    if (!usrdir.empty()) {
        img_roots.push_back(usrdir / "image");
    }

    AcTextureRgba decoded;
    for (const auto& root : img_roots) {
        std::vector<uint8_t> raw;
        if (!read_file_bytes(root / rel, &raw, 2u * 1024u * 1024u)) continue;
        std::vector<TpfNamedTexture> tpfs;
        if (parse_tpf_textures(raw.data(), raw.size(), 512u, &tpfs, nullptr) && !tpfs.empty()) {
            decoded = std::move(tpfs[0].image);
            break;
        }
    }
    auto [ins, _] = cache->emplace(key, std::move(decoded));
    *out_tex = (ins->second.width > 0u) ? &ins->second : nullptr;
    return (*out_tex != nullptr);
}

/* Row-vector 4x4 matrix multiply matching PowerPC Altivec matmul in func_0043A9E4. */
Mat4 mat4_mul_row(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += a.m[i][k] * b.m[k][j];
            r.m[i][j] = s;
        }
    }
    return r;
}

/* Build ACV Decal View-Projection matrix in row-vector convention:
 *   clip = [p_local.x, p_local.y, p_local.z, 1] * (M1 * M2 * M3)
 * where p_local is transformed by inverse of part base bone in bind pose. */
Mat4 build_acv_decal_vp(const AcPlacedDecal& pd) {
    const float rx = pd.f[0], ry = pd.f[1], rz = pd.f[2];
    const float tx = pd.f[3], ty = pd.f[4], tz = pd.f[5];
    const float ortho_sz = std::max(pd.f[6], 1e-4f);

    const float cx = std::cos(rx), sx = std::sin(rx);
    const float cy = std::cos(ry), sy = std::sin(ry);
    const float cz = std::cos(rz), sz = std::sin(rz);

    Mat4 Rx = mat4_identity();
    Rx.m[1][1] =  cx; Rx.m[1][2] = sx;
    Rx.m[2][1] = -sx; Rx.m[2][2] = cx;

    Mat4 Rz = mat4_identity();
    Rz.m[0][0] =  cz; Rz.m[0][1] = sz;
    Rz.m[1][0] = -sz; Rz.m[1][1] = cz;

    Mat4 Ry = mat4_identity();
    Ry.m[0][0] = cy; Ry.m[0][2] = -sy;
    Ry.m[2][0] = sy; Ry.m[2][2] =  cy;

    Mat4 M1 = mat4_mul_row(mat4_mul_row(Rx, Rz), Ry);
    M1.m[3][0] = tx;
    M1.m[3][1] = ty;
    M1.m[3][2] = tz;

    Mat4 M2 = mat4_identity();
    M2.m[3][2] = 10.0f;

    const float inv_s = 2.0f / ortho_sz;
    const float z_scale = 1.0f / (100.0f - 0.1f);
    Mat4 M3{};
    M3.m[0][0] = inv_s;
    M3.m[1][1] = inv_s;
    M3.m[2][2] = z_scale;
    M3.m[3][2] = -0.1f * z_scale;
    M3.m[3][3] = 1.0f;

    return mat4_mul_row(mat4_mul_row(M1, M2), M3);
}

/* Classify an arm FLVER mesh as Right Arm (0, decal part 2) or Left Arm (1, decal part 3). */
int classify_arm_mesh_side(const ParsedFlver& flv, const FlverMesh& mesh) {
    if (mesh.mat_index < flv.materials.size()) {
        const std::string& nm = flv.materials[mesh.mat_index].name;
        if (nm.size() >= 2u) {
            if (nm.compare(nm.size() - 2u, 2u, "_r") == 0) return 0;
            if (nm.compare(nm.size() - 2u, 2u, "_l") == 0) return 1;
        }
    }
    int bi = (mesh.def_bone < flv.bones.size()) ? static_cast<int>(mesh.def_bone) : -1;
    int guard = 0;
    while (bi >= 0 && static_cast<size_t>(bi) < flv.bones.size() && guard++ < 64) {
        const auto& b = flv.bones[static_cast<size_t>(bi)];
        if (b.parent < 0) {
            if (b.name.rfind("r_", 0) == 0 || b.name.rfind("R_", 0) == 0) return 0;
            return 1;
        }
        bi = b.parent;
    }
    return 1;
}

/* Bake all placed decals for one AC decal part onto a 512x512 premultiplied RGBA8 atlas
 * mapped to UV1, using ACV's exact orthographic bind-pose projection and depth occlusion. */
bool bake_part_decal_atlas(const fs::path& usrdir,
                           const AcEquippedLoadout& loadout,
                           const ParsedFlver& flv,
                           const std::vector<Mat4>& bind_world,
                           int base_bone_idx,
                           const std::vector<uint8_t>& mesh_mask,
                           const std::vector<AcPlacedDecal>& decals,
                           std::array<AcTextureRgba, 12>* emblem_cache,
                           std::array<uint8_t, 12>* emblem_cache_state,
                           AcTextureRgba* out_atlas) {
    if (decals.empty() || flv.meshes.empty() || bind_world.empty()) return false;

    constexpr uint32_t kAtlasSz = 512u;
    constexpr uint32_t kDepthSz = 256u;
    constexpr uint32_t kEmbSz   = 256u;

    /* Inverse rigid transform of base bone in bind pose: p_local = R^T * (p_world - t). */
    const Mat4& B = (base_bone_idx >= 0 && static_cast<size_t>(base_bone_idx) < bind_world.size())
                        ? bind_world[static_cast<size_t>(base_bone_idx)]
                        : mat4_identity();
    const float bt[3] = { B.m[0][3], B.m[1][3], B.m[2][3] };

    /* Precompute base-bone-local bind-pose positions once for all included meshes. */
    struct PartMeshGeom {
        size_t mesh_idx = 0;
        std::vector<std::array<float, 3>> local_pos;
    };
    std::vector<PartMeshGeom> geoms;
    for (size_t mi = 0; mi < flv.meshes.size(); ++mi) {
        if (mi < mesh_mask.size() && !mesh_mask[mi]) continue;
        const auto& mesh = flv.meshes[mi];
        if (mesh.verts.empty() || mesh.indices.size() < 3u) continue;
        if (mesh.mat_index < flv.materials.size() && flv.materials[mesh.mat_index].is_emissive) continue;
        PartMeshGeom pg;
        pg.mesh_idx = mi;
        pg.local_pos.resize(mesh.verts.size());
        for (size_t vi = 0; vi < mesh.verts.size(); ++vi) {
            const auto& mv = mesh.verts[vi];
            const Mat4& M = (mv.bone_idx < bind_world.size()) ? bind_world[mv.bone_idx] : mat4_identity();
            float wp[3];
            xf_point(M, mv.pos, wp);
            const float dx = wp[0] - bt[0];
            const float dy = wp[1] - bt[1];
            const float dz = wp[2] - bt[2];
            pg.local_pos[vi][0] = B.m[0][0] * dx + B.m[1][0] * dy + B.m[2][0] * dz;
            pg.local_pos[vi][1] = B.m[0][1] * dx + B.m[1][1] * dy + B.m[2][1] * dz;
            pg.local_pos[vi][2] = B.m[0][2] * dx + B.m[1][2] * dy + B.m[2][2] * dz;
        }
        geoms.push_back(std::move(pg));
    }
    if (geoms.empty()) return false;

    std::vector<float> atlas_f(static_cast<size_t>(kAtlasSz) * kAtlasSz * 4u, 0.0f);
    std::vector<float> depth_buf(static_cast<size_t>(kDepthSz) * kDepthSz, 1.0f);
    bool any_painted = false;

    struct ProjVert { float du, dv, z; };
    std::vector<std::vector<ProjVert>> proj(geoms.size());

    for (const auto& pd : decals) {
        if (pd.tex_id == 0u || pd.tex_id > 11u) continue;
        if ((*emblem_cache_state)[pd.tex_id] == 0u) {
            const std::vector<uint8_t>* blob = (pd.tex_id <= 10u)
                ? &loadout.decal_emblems[static_cast<size_t>(pd.tex_id - 1u)]
                : &loadout.pilot_emblem;
            const bool ok = (!blob->empty() &&
                             rasterize_decal_emblem_rgba8(usrdir, blob->data(), blob->size(),
                                                          kEmbSz, &(*emblem_cache)[pd.tex_id]));
            (*emblem_cache_state)[pd.tex_id] = ok ? 2u : 1u;
        }
        if ((*emblem_cache_state)[pd.tex_id] != 2u) continue;
        const AcTextureRgba& emb = (*emblem_cache)[pd.tex_id];

        const Mat4 VP = build_acv_decal_vp(pd);
        const float size_x = (static_cast<float>(pd.size_x_u8) + 1.0f) * (1.0f / 256.0f);
        const float size_y = (static_cast<float>(pd.size_y_u8) + 1.0f) * (1.0f / 256.0f);
        const float half_inv_sx = 0.5f / size_x;
        const float half_inv_sy = 0.5f / size_y;

        /* Project all part vertices into decal UV + ortho Z space. */
        for (size_t gi = 0; gi < geoms.size(); ++gi) {
            const auto& lp = geoms[gi].local_pos;
            auto& pv = proj[gi];
            pv.resize(lp.size());
            for (size_t vi = 0; vi < lp.size(); ++vi) {
                const float x = lp[vi][0], y = lp[vi][1], z = lp[vi][2];
                const float cx = x * VP.m[0][0] + y * VP.m[1][0] + z * VP.m[2][0] + VP.m[3][0];
                const float cy = x * VP.m[0][1] + y * VP.m[1][1] + z * VP.m[2][1] + VP.m[3][1];
                const float cz = x * VP.m[0][2] + y * VP.m[1][2] + z * VP.m[2][2] + VP.m[3][2];
                pv[vi].du =  cx * half_inv_sx + 0.5f;
                pv[vi].dv = -cy * half_inv_sy + 0.5f;
                pv[vi].z  =  cz;
            }
        }

        /* Pass 1: Software depth buffer mapped tightly over decal_uv [0, 1]^2. */
        std::fill(depth_buf.begin(), depth_buf.end(), 1.0f);
        for (size_t gi = 0; gi < geoms.size(); ++gi) {
            const auto& mesh = flv.meshes[geoms[gi].mesh_idx];
            const auto& pv = proj[gi];
            for (size_t t = 0; t + 2u < mesh.indices.size(); t += 3u) {
                const ProjVert& p0 = pv[mesh.indices[t + 0u]];
                const ProjVert& p1 = pv[mesh.indices[t + 1u]];
                const ProjVert& p2 = pv[mesh.indices[t + 2u]];
                const float min_u = std::min({p0.du, p1.du, p2.du});
                const float max_u = std::max({p0.du, p1.du, p2.du});
                const float min_v = std::min({p0.dv, p1.dv, p2.dv});
                const float max_v = std::max({p0.dv, p1.dv, p2.dv});
                if (max_u < -0.02f || min_u > 1.02f || max_v < -0.02f || min_v > 1.02f) continue;
                if (std::max({p0.z, p1.z, p2.z}) < 0.0f || std::min({p0.z, p1.z, p2.z}) > 1.0f) continue;

                const float x0 = p0.du * kDepthSz, y0 = p0.dv * kDepthSz;
                const float x1 = p1.du * kDepthSz, y1 = p1.dv * kDepthSz;
                const float x2 = p2.du * kDepthSz, y2 = p2.dv * kDepthSz;
                const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                if (std::fabs(area) < 1e-5f) continue;
                const float inv_area = 1.0f / area;

                const int ix0 = std::max(0, static_cast<int>(std::floor(std::min({x0, x1, x2}))));
                const int iy0 = std::max(0, static_cast<int>(std::floor(std::min({y0, y1, y2}))));
                const int ix1 = std::min(static_cast<int>(kDepthSz) - 1, static_cast<int>(std::ceil(std::max({x0, x1, x2}))));
                const int iy1 = std::min(static_cast<int>(kDepthSz) - 1, static_cast<int>(std::ceil(std::max({y0, y1, y2}))));

                for (int py = iy0; py <= iy1; ++py) {
                    const float fy = static_cast<float>(py) + 0.5f;
                    for (int px = ix0; px <= ix1; ++px) {
                        const float fx = static_cast<float>(px) + 0.5f;
                        const float w0 = ((x1 - fx) * (y2 - fy) - (y1 - fy) * (x2 - fx)) * inv_area;
                        const float w1 = ((x2 - fx) * (y0 - fy) - (y2 - fy) * (x0 - fx)) * inv_area;
                        const float w2 = 1.0f - w0 - w1;
                        if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                        const float z = w0 * p0.z + w1 * p1.z + w2 * p2.z;
                        if (z < 0.0f || z > 1.0f) continue;
                        float& db = depth_buf[static_cast<size_t>(py) * kDepthSz + static_cast<size_t>(px)];
                        if (z < db) db = z;
                    }
                }
            }
        }

        /* Pass 2: Rasterize covered triangles into UV1 atlas with 2x2 max-depth occlusion test. */
        for (size_t gi = 0; gi < geoms.size(); ++gi) {
            const auto& mesh = flv.meshes[geoms[gi].mesh_idx];
            const auto& pv = proj[gi];
            for (size_t t = 0; t + 2u < mesh.indices.size(); t += 3u) {
                const uint32_t i0 = mesh.indices[t + 0u];
                const uint32_t i1 = mesh.indices[t + 1u];
                const uint32_t i2 = mesh.indices[t + 2u];
                const ProjVert& p0 = pv[i0];
                const ProjVert& p1 = pv[i1];
                const ProjVert& p2 = pv[i2];
                const float min_du = std::min({p0.du, p1.du, p2.du});
                const float max_du = std::max({p0.du, p1.du, p2.du});
                const float min_dv = std::min({p0.dv, p1.dv, p2.dv});
                const float max_dv = std::max({p0.dv, p1.dv, p2.dv});
                if (max_du < 0.0f || min_du > 1.0f || max_dv < 0.0f || min_dv > 1.0f) continue;
                if (std::max({p0.z, p1.z, p2.z}) < 0.0f || std::min({p0.z, p1.z, p2.z}) > 1.0f) continue;

                const float u0 = mesh.verts[i0].uv1[0], v0 = mesh.verts[i0].uv1[1];
                const float u1 = mesh.verts[i1].uv1[0], v1 = mesh.verts[i1].uv1[1];
                const float u2 = mesh.verts[i2].uv1[0], v2 = mesh.verts[i2].uv1[1];
                if (std::max({u0, u1, u2}) < 0.0f || std::min({u0, u1, u2}) > 1.0f ||
                    std::max({v0, v1, v2}) < 0.0f || std::min({v0, v1, v2}) > 1.0f) continue;

                const float x0 = u0 * kAtlasSz, y0 = v0 * kAtlasSz;
                const float x1 = u1 * kAtlasSz, y1 = v1 * kAtlasSz;
                const float x2 = u2 * kAtlasSz, y2 = v2 * kAtlasSz;
                const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                if (std::fabs(area) < 1e-5f) continue;
                const float inv_area = 1.0f / area;

                const int ix0 = std::max(0, static_cast<int>(std::floor(std::min({x0, x1, x2}))));
                const int iy0 = std::max(0, static_cast<int>(std::floor(std::min({y0, y1, y2}))));
                const int ix1 = std::min(static_cast<int>(kAtlasSz) - 1, static_cast<int>(std::ceil(std::max({x0, x1, x2}))));
                const int iy1 = std::min(static_cast<int>(kAtlasSz) - 1, static_cast<int>(std::ceil(std::max({y0, y1, y2}))));

                for (int py = iy0; py <= iy1; ++py) {
                    const float fy = static_cast<float>(py) + 0.5f;
                    for (int px = ix0; px <= ix1; ++px) {
                        const float fx = static_cast<float>(px) + 0.5f;
                        const float w0 = ((x1 - fx) * (y2 - fy) - (y1 - fy) * (x2 - fx)) * inv_area;
                        const float w1 = ((x2 - fx) * (y0 - fy) - (y2 - fy) * (x0 - fx)) * inv_area;
                        const float w2 = 1.0f - w0 - w1;
                        if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;

                        const float du = w0 * p0.du + w1 * p1.du + w2 * p2.du;
                        const float dv = w0 * p0.dv + w1 * p1.dv + w2 * p2.dv;
                        const float z  = w0 * p0.z  + w1 * p1.z  + w2 * p2.z;
                        if (!std::isfinite(du) || !std::isfinite(dv) || !std::isfinite(z) ||
                            du < 0.0f || du > 1.0f || dv < 0.0f || dv > 1.0f || z < 0.0f || z > 1.0f) continue;

                        /* 2x2 max-depth occlusion test matching Flver_ACPartsPaint.fpo. */
                        const float dfx = du * static_cast<float>(kDepthSz) - 0.5f;
                        const float dfy = dv * static_cast<float>(kDepthSz) - 0.5f;
                        const int dx0 = std::clamp(static_cast<int>(std::floor(dfx)), 0, static_cast<int>(kDepthSz) - 1);
                        const int dy0 = std::clamp(static_cast<int>(std::floor(dfy)), 0, static_cast<int>(kDepthSz) - 1);
                        const int dx1 = std::min(dx0 + 1, static_cast<int>(kDepthSz) - 1);
                        const int dy1 = std::min(dy0 + 1, static_cast<int>(kDepthSz) - 1);
                        const float dmax = std::max({
                            depth_buf[static_cast<size_t>(dy0) * kDepthSz + static_cast<size_t>(dx0)],
                            depth_buf[static_cast<size_t>(dy0) * kDepthSz + static_cast<size_t>(dx1)],
                            depth_buf[static_cast<size_t>(dy1) * kDepthSz + static_cast<size_t>(dx0)],
                            depth_buf[static_cast<size_t>(dy1) * kDepthSz + static_cast<size_t>(dx1)]
                        });
                        if (z > dmax + 0.00025f) continue;

                        float smp[4];
                        sample_rgba_bilinear_local(emb, du, dv, smp);
                        if (smp[3] <= 0.002f) continue;

                        /* Premultiplied Porter-Duff Over: src_premul + dst_premul * (1 - src_a). */
                        float* dst = &atlas_f[(static_cast<size_t>(py) * kAtlasSz + static_cast<size_t>(px)) * 4u];
                        const float inv_sa = 1.0f - smp[3];
                        dst[0] = smp[0] + dst[0] * inv_sa;
                        dst[1] = smp[1] + dst[1] * inv_sa;
                        dst[2] = smp[2] + dst[2] * inv_sa;
                        dst[3] = smp[3] + dst[3] * inv_sa;
                        any_painted = true;
                    }
                }
            }
        }
    }

    if (!any_painted) return false;

    /* Premultiplied RGBA8 output: transparent (0,0,0,0) texels adjacent to painted
     * pixels interpolate cleanly under bilinear filtering without dark fringes. */
    out_atlas->width  = kAtlasSz;
    out_atlas->height = kAtlasSz;
    out_atlas->rgba.resize(static_cast<size_t>(kAtlasSz) * kAtlasSz * 4u);
    for (size_t i = 0; i < out_atlas->rgba.size(); ++i) {
        out_atlas->rgba[i] = static_cast<uint8_t>(std::clamp(atlas_f[i] * 255.0f + 0.5f, 0.0f, 255.0f));
    }
    return true;
}

} /* namespace */

/* =========================================================================
 * Public Low-Level Decoders
 * ========================================================================= */

bool inflate_raw(const uint8_t* src, size_t src_len, std::vector<uint8_t>* out,
                 size_t max_out, std::string* err) {
    if (!src || !out) {
        if (err) *err = "inflate: null argument";
        return false;
    }
    BitReaderLsb br{src, src_len, 0, 0, 0};

    /* Prebuild RFC 1951 fixed Huffman tables lazily. */
    static const auto kFixed = [] {
        struct Pair { HuffTable lit, dist; };
        Pair p{};
        std::array<uint8_t, 288> ll{};
        for (int i = 0; i <= 143; ++i) ll[i] = 8;
        for (int i = 144; i <= 255; ++i) ll[i] = 9;
        for (int i = 256; i <= 279; ++i) ll[i] = 7;
        for (int i = 280; i <= 287; ++i) ll[i] = 8;
        p.lit.build(ll.data(), 288);

        std::array<uint8_t, 32> dl{};
        dl.fill(5);
        p.dist.build(dl.data(), 32);
        return p;
    }();

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, &bfinal) || !br.read_bits(2, &btype)) {
            if (err) *err = "inflate: truncated block header";
            return false;
        }
        if (btype == 0u) {
            uint8_t hdr[4];
            if (!br.read_bytes_aligned(hdr, 4)) {
                if (err) *err = "inflate: truncated stored header";
                return false;
            }
            const uint16_t len  = le16(hdr + 0);
            const uint16_t nlen = le16(hdr + 2);
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) {
                if (err) *err = "inflate: stored block length mismatch";
                return false;
            }
            if (out->size() + len > max_out) {
                if (err) *err = "inflate: output limit exceeded on stored block";
                return false;
            }
            const size_t old_sz = out->size();
            out->resize(old_sz + len);
            if (!br.read_bytes_aligned(out->data() + old_sz, len)) {
                if (err) *err = "inflate: truncated stored block payload";
                return false;
            }
        } else if (btype == 1u) {
            if (!inflate_huffman_block(br, kFixed.lit, kFixed.dist, out, max_out, err)) {
                return false;
            }
        } else if (btype == 2u) {
            uint32_t hlit_r = 0, hdist_r = 0, hclen_r = 0;
            if (!br.read_bits(5, &hlit_r) || !br.read_bits(5, &hdist_r) ||
                !br.read_bits(4, &hclen_r)) {
                if (err) *err = "inflate: truncated dynamic header";
                return false;
            }
            const int hlit  = static_cast<int>(hlit_r) + 257;
            const int hdist = static_cast<int>(hdist_r) + 1;
            const int hclen = static_cast<int>(hclen_r) + 4;
            if (hlit > 286 || hdist > 30) {
                if (err) *err = "inflate: invalid dynamic table sizes";
                return false;
            }

            static constexpr uint8_t kClOrder[19] = {
                16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
            };
            std::array<uint8_t, 19> cl_len{};
            for (int i = 0; i < hclen; ++i) {
                uint32_t v = 0;
                if (!br.read_bits(3, &v)) {
                    if (err) *err = "inflate: truncated code-length table";
                    return false;
                }
                cl_len[kClOrder[i]] = static_cast<uint8_t>(v);
            }
            HuffTable cl_tab;
            if (!cl_tab.build(cl_len.data(), 19)) {
                if (err) *err = "inflate: invalid code-length Huffman tree";
                return false;
            }

            const int total = hlit + hdist;
            std::array<uint8_t, 320> lens{};
            int idx = 0;
            while (idx < total) {
                uint16_t sym = 0;
                if (!cl_tab.decode(br, &sym)) {
                    if (err) *err = "inflate: invalid code-length symbol";
                    return false;
                }
                if (sym < 16u) {
                    lens[static_cast<size_t>(idx++)] = static_cast<uint8_t>(sym);
                } else {
                    uint8_t val = 0;
                    int rep = 0;
                    uint32_t ex = 0;
                    if (sym == 16u) {
                        if (idx == 0 || !br.read_bits(2, &ex)) {
                            if (err) *err = "inflate: invalid repeat-16";
                            return false;
                        }
                        val = lens[static_cast<size_t>(idx - 1)];
                        rep = 3 + static_cast<int>(ex);
                    } else if (sym == 17u) {
                        if (!br.read_bits(3, &ex)) return false;
                        val = 0;
                        rep = 3 + static_cast<int>(ex);
                    } else if (sym == 18u) {
                        if (!br.read_bits(7, &ex)) return false;
                        val = 0;
                        rep = 11 + static_cast<int>(ex);
                    } else {
                        return false;
                    }
                    if (idx + rep > total) {
                        if (err) *err = "inflate: code-length RLE overflow";
                        return false;
                    }
                    for (int r = 0; r < rep; ++r) lens[static_cast<size_t>(idx++)] = val;
                }
            }
            if (lens[256] == 0u) {
                if (err) *err = "inflate: missing end-of-block code 256";
                return false;
            }
            HuffTable lit_tab, dist_tab;
            if (!lit_tab.build(lens.data(), hlit) ||
                !dist_tab.build(lens.data() + hlit, hdist)) {
                if (err) *err = "inflate: invalid dynamic Huffman trees";
                return false;
            }
            if (!inflate_huffman_block(br, lit_tab, dist_tab, out, max_out, err)) {
                return false;
            }
        } else {
            if (err) *err = "inflate: invalid block type 3";
            return false;
        }
    } while (!bfinal);

    return true;
}

bool inflate_zlib(const uint8_t* src, size_t src_len, std::vector<uint8_t>* out,
                  size_t max_out, std::string* err) {
    if (!src || !out || src_len < 6u) {
        if (err) *err = "zlib: input too small";
        return false;
    }
    const uint8_t cmf = src[0];
    const uint8_t flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u ||
        ((static_cast<uint32_t>(cmf) * 256u + flg) % 31u) != 0u ||
        (flg & 0x20u) != 0u) {
        if (err) *err = "zlib: invalid header";
        return false;
    }
    return inflate_raw(src + 2u, src_len - 2u, out, max_out, err);
}

bool decompress_dcx(const uint8_t* src, size_t src_len, std::vector<uint8_t>* out,
                    std::string* err) {
    if (!src || !out || src_len < 44u) {
        if (err) *err = "DCX too small";
        return false;
    }
    if (std::memcmp(src, "DCX\0", 4) != 0) {
        /* Allow already-uncompressed payloads to pass through if caller supplies raw data. */
        if (std::memcmp(src, "BND3", 4) == 0 || std::memcmp(src, "TPF\0", 4) == 0 ||
            std::memcmp(src, "FLVER\0", 6) == 0) {
            out->assign(src, src + src_len);
            return true;
        }
        if (err) *err = "DCX invalid magic";
        return false;
    }

    auto find_tag = [&](const char tag[4], size_t max_scan) -> size_t {
        const size_t lim = std::min(src_len, max_scan);
        for (size_t i = 0; i + 4u <= lim; i += 4u) {
            if (std::memcmp(src + i, tag, 4) == 0) return i;
        }
        return std::string::npos;
    };

    const size_t dcs = find_tag("DCS\0", 64u);
    const size_t dcp = find_tag("DCP\0", 96u);
    if (dcs == std::string::npos || dcp == std::string::npos ||
        dcs + 12u > src_len || dcp + 8u > src_len) {
        if (err) *err = "DCX missing DCS/DCP chunks";
        return false;
    }
    const uint32_t uncomp_sz = be32(src + dcs + 4u);
    if (uncomp_sz == 0u || uncomp_sz > kMaxDecompBytes) {
        if (err) *err = "DCX uncompressed size out of range";
        return false;
    }

    out->clear();
    out->reserve(uncomp_sz);

    if (std::memcmp(src + dcp + 4u, "DFLT", 4) == 0) {
        const size_t dca = find_tag("DCA\0", 160u);
        if (dca == std::string::npos || dca + 8u >= src_len) {
            if (err) *err = "DCX DFLT missing DCA chunk";
            return false;
        }
        if (!inflate_zlib(src + dca + 8u, src_len - (dca + 8u), out, kMaxDecompBytes, err)) {
            return false;
        }
        return out->size() == uncomp_sz;
    }

    if (std::memcmp(src + dcp + 4u, "EDGE", 4) == 0) {
        const size_t egdt = find_tag("EgdT", 256u);
        if (egdt == std::string::npos || egdt + 32u > src_len) {
            if (err) *err = "DCX EDGE missing EgdT chunk";
            return false;
        }
        const uint32_t ent_off = be32(src + egdt + 8u);
        const uint32_t ent_sz  = be32(src + egdt + 12u);
        const uint32_t egdt_sz = be32(src + egdt + 24u);
        const uint32_t cnt     = be32(src + egdt + 28u);
        if (ent_sz < 16u || cnt == 0u || cnt > 4096u ||
            egdt + egdt_sz > src_len ||
            egdt + ent_off + static_cast<size_t>(cnt) * ent_sz > src_len) {
            if (err) *err = "DCX EDGE EgdT table out of bounds";
            return false;
        }
        const size_t data_base = egdt + egdt_sz;
        for (uint32_t i = 0; i < cnt; ++i) {
            const uint8_t* ep = src + egdt + ent_off + static_cast<size_t>(i) * ent_sz;
            const uint32_t off     = be32(ep + 4u);
            const uint32_t csz     = be32(ep + 8u);
            const uint32_t is_comp = be32(ep + 12u);
            if (data_base + off > src_len || csz > src_len - (data_base + off)) {
                if (err) *err = "DCX EDGE chunk out of bounds";
                return false;
            }
            if (is_comp == 1u) {
                if (!inflate_raw(src + data_base + off, csz, out, kMaxDecompBytes, err)) {
                    return false;
                }
            } else {
                if (out->size() + csz > kMaxDecompBytes) {
                    if (err) *err = "DCX EDGE raw chunk exceeds limit";
                    return false;
                }
                out->insert(out->end(), src + data_base + off, src + data_base + off + csz);
            }
        }
        if (out->size() != uncomp_sz) {
            if (err) *err = "DCX EDGE uncompressed size mismatch";
            return false;
        }
        return true;
    }

    if (err) *err = "DCX unsupported compression algorithm";
    return false;
}

bool extract_bnd3_primary_flver(const uint8_t* bnd, size_t bnd_len,
                                std::vector<uint8_t>* flver_out, std::string* err) {
    if (!bnd || !flver_out || bnd_len < 0x20u || std::memcmp(bnd, "BND3", 4) != 0) {
        if (err) *err = "BND3 invalid header";
        return false;
    }
    const uint8_t  fmt        = bnd[0x0Cu];
    const uint32_t cnt        = be32(bnd + 0x10u);
    const size_t   stride     = (fmt & 0x20u) ? 24u : 20u;
    if (cnt > 4096u || 0x20u + static_cast<size_t>(cnt) * stride > bnd_len) {
        if (err) *err = "BND3 directory out of bounds";
        return false;
    }

    size_t best_off = 0, best_sz = 0;
    bool   found_primary = false;
    size_t fallback_off = 0, fallback_sz = 0;
    bool   found_fallback = false;

    for (uint32_t i = 0; i < cnt; ++i) {
        const uint8_t* ep = bnd + 0x20u + static_cast<size_t>(i) * stride;
        const uint32_t sz       = be32(ep + 4u);
        const uint32_t off      = be32(ep + 8u);
        const uint32_t name_off = be32(ep + 16u);
        if (off > bnd_len || sz > bnd_len - off) continue;
        const std::string name = to_lower_ascii(read_cstr_bounded(bnd, bnd_len, name_off));
        const bool is_flv = (name.size() >= 4 && name.compare(name.size() - 4, 4, ".flv") == 0);
        if (!is_flv) continue;

        const bool is_lod = (name.find("_l1.flv") != std::string::npos ||
                             name.find("_l2.flv") != std::string::npos ||
                             name.find("_l3.flv") != std::string::npos);
        if (!is_lod && !found_primary) {
            best_off = off; best_sz = sz; found_primary = true;
            break;
        }
        if (!found_fallback) {
            fallback_off = off; fallback_sz = sz; found_fallback = true;
        }
    }

    if (found_primary) {
        flver_out->assign(bnd + best_off, bnd + best_off + best_sz);
        return true;
    }
    if (found_fallback) {
        flver_out->assign(bnd + fallback_off, bnd + fallback_off + fallback_sz);
        return true;
    }
    if (err) *err = "BND3 contains no .flv entry";
    return false;
}

bool decompress_edge_index_chunk(const uint8_t* blob, size_t blob_len,
                                 uint32_t num_indices,
                                 std::vector<uint16_t>* out_indices, std::string* err) {
    if (!blob || !out_indices || blob_len < 8u || num_indices < 3u) {
        if (err) *err = "Edge chunk too small";
        return false;
    }
    const uint16_t num_nbit   = be16(blob + 0u);
    const uint16_t base_delta = be16(blob + 2u);
    const uint16_t num_1bytes = be16(blob + 4u);
    const uint8_t  bpd        = blob[6u];
    if (bpd > 16u) {
        if (err) *err = "Edge chunk bits-per-delta > 16";
        return false;
    }

    const uint32_t num_tris   = num_indices / 3u;
    const size_t   num_2bytes = (static_cast<size_t>(num_tris) * 2u + 7u) / 8u;
    const size_t   num_nbytes = (static_cast<size_t>(num_nbit) * static_cast<size_t>(bpd) + 7u) / 8u;
    const size_t   off_1bit   = 8u;
    const size_t   off_2bit   = off_1bit + num_1bytes;
    const size_t   off_nbit   = off_2bit + num_2bytes;
    if (off_nbit + num_nbytes > blob_len) {
        if (err) *err = "Edge chunk bitstreams exceed buffer length";
        return false;
    }

    const uint8_t* bit1 = blob + off_1bit;
    const uint8_t* bit2 = blob + off_2bit;
    const uint8_t* nbit = blob + off_nbit;

    /* 1. Expand N-bit stream (MSB-first) -> 16-bit deltas. */
    std::vector<uint16_t> deltas(num_nbit, 0u);
    if (bpd > 0u) {
        size_t bit_pos = 0;
        for (uint16_t i = 0; i < num_nbit; ++i) {
            const size_t bp = bit_pos >> 3;
            const uint32_t b0 = (bp < num_nbytes)      ? nbit[bp]      : 0u;
            const uint32_t b1 = (bp + 1u < num_nbytes) ? nbit[bp + 1u] : 0u;
            const uint32_t b2 = (bp + 2u < num_nbytes) ? nbit[bp + 2u] : 0u;
            uint32_t buf = (b0 << 24) | (b1 << 16) | (b2 << 8);
            buf <<= (bit_pos & 7u);
            deltas[i] = static_cast<uint16_t>(buf >> (32u - bpd));
            bit_pos += bpd;
        }
    }

    /* 2. Subtract baseDelta and apply 8-lane SPU prefix sum. */
    for (uint16_t i = 0; i < num_nbit; ++i) {
        deltas[i] = static_cast<uint16_t>(deltas[i] - base_delta);
    }
    for (uint16_t i = 8; i < num_nbit; ++i) {
        deltas[i] = static_cast<uint16_t>(deltas[i] + deltas[i - 8u]);
    }

    /* 3. Interleave sequential + unique vertices via 1-bit stream. */
    const size_t num_1bits = static_cast<size_t>(num_1bytes) * 8u;
    std::vector<uint16_t> seq_out(num_1bits, 0u);
    size_t   ui  = 0;
    uint16_t seq = 0;
    for (size_t i = 0; i < num_1bits; ++i) {
        const uint8_t bit = static_cast<uint8_t>((bit1[i >> 3] >> (7u - (i & 7u))) & 1u);
        if (bit) {
            seq_out[i] = (ui < deltas.size()) ? deltas[ui++] : 0u;
        } else {
            seq_out[i] = seq++;
        }
    }

    /* 4. Expand triangles via 2-bit connectivity stream. */
    out_indices->clear();
    out_indices->reserve(static_cast<size_t>(num_tris) * 3u);
    uint16_t tb[3] = {0, 0, 0};
    size_t   ci    = 0;
    for (uint32_t t = 0; t < num_tris; ++t) {
        const uint8_t cfg = static_cast<uint8_t>((bit2[t >> 2] >> (6u - 2u * (t & 3u))) & 3u);
        auto next_v = [&]() -> uint16_t {
            return (ci < seq_out.size()) ? seq_out[ci++] : 0u;
        };
        switch (cfg) {
            case 0:
                tb[1] = tb[2];
                tb[2] = next_v();
                break;
            case 1:
                tb[0] = tb[2];
                tb[2] = next_v();
                break;
            case 2: {
                const uint16_t tmp = tb[0];
                tb[0] = tb[1];
                tb[1] = tmp;
                tb[2] = next_v();
                break;
            }
            default:
                tb[0] = next_v();
                tb[1] = next_v();
                tb[2] = next_v();
                break;
        }
        out_indices->push_back(tb[0]);
        out_indices->push_back(tb[1]);
        out_indices->push_back(tb[2]);
    }
    return true;
}

bool decode_dxt_rgba8(const uint8_t* src, size_t src_len, uint32_t width, uint32_t height,
                      bool is_dxt5, std::vector<uint8_t>* rgba_out) {
    if (!src || !rgba_out || width == 0u || height == 0u ||
        width > kMaxTexDimRaw || height > kMaxTexDimRaw) {
        return false;
    }
    const uint32_t bx_cnt = (width + 3u) / 4u;
    const uint32_t by_cnt = (height + 3u) / 4u;
    const size_t   bsize  = is_dxt5 ? 16u : 8u;
    const size_t   need   = static_cast<size_t>(bx_cnt) * static_cast<size_t>(by_cnt) * bsize;
    if (need > src_len) return false;

    rgba_out->assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 255u);

    auto expand_rgb565 = [](uint16_t c, uint8_t rgb[4]) {
        const uint32_t r = (c >> 11) & 31u;
        const uint32_t g = (c >> 5)  & 63u;
        const uint32_t b =  c        & 31u;
        rgb[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
        rgb[1] = static_cast<uint8_t>((g << 2) | (g >> 4));
        rgb[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
        rgb[3] = 255u;
    };

    size_t pos = 0;
    for (uint32_t by = 0; by < by_cnt; ++by) {
        for (uint32_t bx = 0; bx < bx_cnt; ++bx) {
            const uint8_t* blk = src + pos;
            pos += bsize;

            uint8_t alphas[8];
            uint64_t a_bits = 0;
            const uint8_t* cblk = blk;
            if (is_dxt5) {
                alphas[0] = blk[0];
                alphas[1] = blk[1];
                if (alphas[0] > alphas[1]) {
                    for (int k = 1; k <= 6; ++k) {
                        alphas[k + 1] = static_cast<uint8_t>(((7 - k) * alphas[0] + k * alphas[1] + 3) / 7);
                    }
                } else {
                    for (int k = 1; k <= 4; ++k) {
                        alphas[k + 1] = static_cast<uint8_t>(((5 - k) * alphas[0] + k * alphas[1] + 2) / 5);
                    }
                    alphas[6] = 0u;
                    alphas[7] = 255u;
                }
                for (int i = 0; i < 6; ++i) {
                    a_bits |= static_cast<uint64_t>(blk[2 + i]) << (8 * i);
                }
                cblk = blk + 8;
            }

            const uint16_t c0 = le16(cblk + 0);
            const uint16_t c1 = le16(cblk + 2);
            uint8_t pal[4][4];
            expand_rgb565(c0, pal[0]);
            expand_rgb565(c1, pal[1]);
            if (is_dxt5 || c0 > c1) {
                for (int ch = 0; ch < 3; ++ch) {
                    pal[2][ch] = static_cast<uint8_t>((2u * pal[0][ch] + pal[1][ch] + 1u) / 3u);
                    pal[3][ch] = static_cast<uint8_t>((pal[0][ch] + 2u * pal[1][ch] + 1u) / 3u);
                }
                pal[2][3] = 255u;
                pal[3][3] = 255u;
            } else {
                for (int ch = 0; ch < 3; ++ch) {
                    pal[2][ch] = static_cast<uint8_t>((pal[0][ch] + pal[1][ch]) / 2u);
                    pal[3][ch] = 0u;
                }
                pal[2][3] = 255u;
                pal[3][3] = 0u;
            }
            const uint32_t c_bits = static_cast<uint32_t>(cblk[4]) |
                                    (static_cast<uint32_t>(cblk[5]) << 8) |
                                    (static_cast<uint32_t>(cblk[6]) << 16) |
                                    (static_cast<uint32_t>(cblk[7]) << 24);

            for (uint32_t py = 0; py < 4u; ++py) {
                const uint32_t y = by * 4u + py;
                if (y >= height) continue;
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t x = bx * 4u + px;
                    if (x >= width) continue;
                    const uint32_t pi = py * 4u + px;
                    const uint32_t ci = (c_bits >> (2u * pi)) & 3u;
                    uint8_t* dst = &(*rgba_out)[(static_cast<size_t>(y) * width + x) * 4u];
                    dst[0] = pal[ci][0];
                    dst[1] = pal[ci][1];
                    dst[2] = pal[ci][2];
                    dst[3] = is_dxt5 ? alphas[(a_bits >> (3u * pi)) & 7u] : pal[ci][3];
                }
            }
        }
    }
    return true;
}

bool parse_tpf_textures(const uint8_t* tpf, size_t tpf_len, uint32_t max_dim,
                        std::vector<TpfNamedTexture>* out, std::string* err) {
    if (!tpf || !out || tpf_len < 16u || std::memcmp(tpf, "TPF\0", 4) != 0) {
        if (err) *err = "TPF invalid header";
        return false;
    }
    const uint32_t cnt = be32(tpf + 8u);
    if (cnt > 256u || 16u + static_cast<size_t>(cnt) * 32u > tpf_len) {
        if (err) *err = "TPF table out of bounds";
        return false;
    }

    out->clear();
    out->reserve(cnt);
    size_t pos = 16u;
    for (uint32_t i = 0; i < cnt; ++i) {
        if (pos + 32u > tpf_len) break;
        const uint8_t* ep = tpf + pos;
        const uint32_t off      = be32(ep + 0u);
        const uint32_t sz       = be32(ep + 4u);
        const uint8_t  fmt      = ep[8u];
        const uint16_t w        = be16(ep + 12u);
        const uint16_t h        = be16(ep + 14u);
        const uint32_t name_off = be32(ep + 24u);
        const uint32_t has_flt  = be32(ep + 28u);
        pos += 32u;
        if (has_flt == 1u) {
            if (pos + 8u > tpf_len) break;
            const uint32_t flt_sz = be32(tpf + pos + 4u);
            if (flt_sz > tpf_len - (pos + 8u)) break;
            pos += 8u + flt_sz;
        }
        if (off > tpf_len || sz > tpf_len - off) continue;
        if (fmt != 0u && fmt != 5u) continue; /* DXT1 or DXT5 */

        TpfNamedTexture nt;
        nt.stem_lower   = stem_lower_from_path(read_cstr_bounded(tpf, tpf_len, name_off));
        nt.image.width  = w;
        nt.image.height = h;
        if (!decode_dxt_rgba8(tpf + off, sz, w, h, fmt == 5u, &nt.image.rgba)) {
            continue;
        }
        while (max_dim > 0u && (nt.image.width > max_dim || nt.image.height > max_dim) &&
               nt.image.width >= 2u && nt.image.height >= 2u) {
            downscale_half_rgba8(&nt.image);
        }
        out->push_back(std::move(nt));
    }
    return !out->empty();
}

bool rasterize_decal_emblem_rgba8(const fs::path& usrdir,
                                  const uint8_t* emblem_blob, size_t emblem_bytes,
                                  uint32_t size_px, AcTextureRgba* out_premul) {
    if (!emblem_blob || emblem_bytes < 0x70Cu || !out_premul) return false;
    size_px = std::clamp(size_px, 32u, 512u);
    out_premul->width  = size_px;
    out_premul->height = size_px;
    out_premul->rgba.assign(static_cast<size_t>(size_px) * size_px * 4u, 0u);

    std::unordered_map<uint32_t, AcTextureRgba> piece_cache;
    int drawn = 0;
    const float inv_sz = 1.0f / static_cast<float>(size_px);

    for (int i = 0; i < 128; ++i) {
        const uint8_t* L = emblem_blob + 0x0Cu + static_cast<size_t>(i) * 14u;
        const uint16_t raw_id   = be16(L + 6u);
        const uint16_t piece_id = static_cast<uint16_t>(raw_id & 0x0FFFu);
        if (piece_id == 0u) continue;

        const uint16_t flags_t  = be16(L + 4u);
        const bool is_preset    = (flags_t & 0x0100u) != 0u;
        const unsigned transp   = static_cast<unsigned>(flags_t >> 9) & 0x7Fu;
        const float layer_alpha = std::clamp((100.0f - static_cast<float>(transp)) * 0.01f, 0.0f, 1.0f);
        if (layer_alpha <= 0.005f) continue;

        const AcTextureRgba* tex = nullptr;
        if (!load_emblem_piece_tpf(usrdir, is_preset, piece_id, &piece_cache, &tex)) continue;

        const float tr = is_preset ? 1.0f : static_cast<float>(static_cast<uint8_t>(~L[1])) * (1.0f / 255.0f);
        const float tg = is_preset ? 1.0f : static_cast<float>(static_cast<uint8_t>(~L[2])) * (1.0f / 255.0f);
        const float tb = is_preset ? 1.0f : static_cast<float>(static_cast<uint8_t>(~L[3])) * (1.0f / 255.0f);

        const int8_t sx_raw = static_cast<int8_t>(L[8]);
        const int8_t sy_raw = static_cast<int8_t>(L[9]);
        const uint16_t trans_rot = be16(L + 12u);

        const float sx_val = (sx_raw == 0) ? 32.0f : static_cast<float>(sx_raw);
        const float sy_val = (sy_raw == 0) ? 32.0f : static_cast<float>(sy_raw);
        const float sx = is_preset ? 1.0f : (sx_val / 32.0f);
        const float sy = is_preset ? 1.0f : (sy_val / 32.0f);
        const float ox = is_preset ? 0.0f : (static_cast<float>(L[10]) / 256.0f) * ((trans_rot & 0x0200u) ? -1.0f : 1.0f);
        const float oy = is_preset ? 0.0f : (static_cast<float>(L[11]) / 256.0f) * ((trans_rot & 0x0100u) ? -1.0f : 1.0f);

        const unsigned rot_frac = (trans_rot >> 12) & 0x0Fu;
        const float rot_deg = is_preset ? 0.0f :
            (static_cast<float>(L[0]) + static_cast<float>(rot_frac) * 0.0625f) *
            ((trans_rot & 0x0800u) ? -1.0f : 1.0f);
        const float rad = rot_deg * (3.14159265f / 180.0f);
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);

        for (uint32_t y = 0; y < size_px; ++y) {
            const float dy = ((static_cast<float>(y) + 0.5f) * inv_sz - 0.5f) - oy;
            for (uint32_t x = 0; x < size_px; ++x) {
                const float dx = ((static_cast<float>(x) + 0.5f) * inv_sz - 0.5f) - ox;
                const float rx = (dx * cs + dy * sn) / sx + 0.5f;
                const float ry = (-dx * sn + dy * cs) / sy + 0.5f;
                if (rx < 0.0f || rx > 1.0f || ry < 0.0f || ry > 1.0f) continue;
                float smp[4];
                sample_rgba_bilinear_local(*tex, rx, ry, smp);
                const float sa = smp[3] * layer_alpha;
                if (sa <= 0.005f) continue;
                uint8_t* dst = out_premul->rgba.data() + (static_cast<size_t>(y) * size_px + x) * 4u;
                blend_straight_over(dst, smp[0] * tr, smp[1] * tg, smp[2] * tb, sa);
            }
        }
        ++drawn;
    }

    if (drawn == 0) {
        out_premul->width = out_premul->height = 0u;
        out_premul->rgba.clear();
        return false;
    }

    /* Convert straight RGBA8 to premultiplied RGBA8 for fringe-free bilinear decal sampling. */
    const size_t npix = static_cast<size_t>(size_px) * size_px;
    for (size_t i = 0; i < npix; ++i) {
        uint8_t* p = out_premul->rgba.data() + i * 4u;
        const uint32_t a = p[3];
        p[0] = static_cast<uint8_t>((static_cast<uint32_t>(p[0]) * a + 127u) / 255u);
        p[1] = static_cast<uint8_t>((static_cast<uint32_t>(p[1]) * a + 127u) / 255u);
        p[2] = static_cast<uint8_t>((static_cast<uint32_t>(p[2]) * a + 127u) / 255u);
    }
    return true;
}

/* =========================================================================
 * Full AC Assembly Pipeline
 * ========================================================================= */

bool assemble_ac_render_scene(const fs::path& usrdir, const AcEquippedLoadout& loadout,
                              AcRenderScene* out, std::string* err) {
    if (!out || usrdir.empty()) {
        if (err) *err = "Invalid USRDIR or output pointer";
        return false;
    }
    AcPartsCatalog catalog;
    catalog.load_from_usrdir(usrdir, nullptr); /* non-fatal: falls back to part_id == model_id */

    AcRenderScene scene;
    scene.fingerprint = ac_loadout_fingerprint(loadout);
    scene.ac_name     = loadout.ac_name.empty() ? "ARMORED CORE" : loadout.ac_name;

    float full_min[3] = {  1e9f,  1e9f,  1e9f };
    float full_max[3] = { -1e9f, -1e9f, -1e9f };
    float bust_min[3] = {  1e9f,  1e9f,  1e9f };
    float bust_max[3] = { -1e9f, -1e9f, -1e9f };
    float head_min[3] = {  1e9f,  1e9f,  1e9f };
    float head_max[3] = { -1e9f, -1e9f, -1e9f };
    bool  has_full    = false;
    bool  has_bust    = false;
    bool  has_head    = false;

    std::array<AcTextureRgba, 12> decal_emblem_cache{};
    std::array<uint8_t, 12>       decal_emblem_state{}; /* 0=unloaded, 1=empty, 2=ready */

    auto append_part = [&](const ParsedFlver& flv,
                           const std::vector<TpfNamedTexture>& tpfs,
                           const std::vector<Mat4>& bone_world,
                           const AcPartPaint& paint,
                           bool is_head,
                           bool is_core,
                           int32_t decal_tex_default = -1,
                           const std::vector<int32_t>* per_mesh_decal_tex = nullptr,
                           uint32_t extra_rgba = 0x808080FFu) {
        /* Register this part's textures and build stem -> texture index map. */
        std::unordered_map<std::string, int32_t> tex_map;
        tex_map.reserve(tpfs.size());
        for (const auto& nt : tpfs) {
            const int32_t idx = static_cast<int32_t>(scene.textures.size());
            scene.textures.push_back(nt.image);
            tex_map[nt.stem_lower] = idx;
        }

        auto find_tex = [&](const std::string& stem) -> int32_t {
            if (stem.empty()) return -1;
            const auto it = tex_map.find(stem);
            return (it != tex_map.end()) ? it->second : -1;
        };

        /* Register materials for this part. */
        const uint32_t mat_base = static_cast<uint32_t>(scene.materials.size());
        const size_t n_mats = std::max<size_t>(1u, flv.materials.size());
        for (size_t mi = 0; mi < n_mats; ++mi) {
            AcMaterial mat;
            mat.paint_rgba = paint.rgba;
            mat.extra_rgba = extra_rgba;
            if (mi < flv.materials.size()) {
                const auto& fm = flv.materials[mi];
                mat.is_emissive = fm.is_emissive;
                std::string base_stem = !fm.diffuse_stem.empty() ? fm.diffuse_stem : fm.emission_stem;
                /* Repair FromSoft FLVER material atlas typos (e.g. am0311 am0310_02_l pairing
                 * am0311_01 diffuse with am0311_02_n normal) when the normal's atlas exists. */
                if (!fm.is_emissive && fm.normal_stem.size() > 2u &&
                    fm.normal_stem.compare(fm.normal_stem.size() - 2u, 2u, "_n") == 0) {
                    const std::string nrm_base = fm.normal_stem.substr(0, fm.normal_stem.size() - 2u);
                    if (nrm_base != base_stem &&
                        find_tex(nrm_base) >= 0 && find_tex(nrm_base + "_c") >= 0) {
                        base_stem = nrm_base;
                    }
                }
                mat.diffuse_tex = find_tex(base_stem);
                mat.mask_tex    = find_tex(base_stem + "_c");
                mat.normal_tex  = find_tex(!fm.normal_stem.empty() ? fm.normal_stem : (base_stem + "_n"));
                mat.spec_tex    = find_tex(find_tex(base_stem + "_s") >= 0 ? (base_stem + "_s") : fm.spec_stem);
                if (!fm.is_emissive) {
                    mat.decal_tex = decal_tex_default;
                }
            } else {
                mat.decal_tex = decal_tex_default;
            }
            scene.materials.push_back(mat);
        }

        /* Compute core top Y threshold for bust framing if this is the core. */
        float core_top_y = -1e9f;
        if (is_core && !bone_world.empty()) {
            core_top_y = bone_world[0].m[1][3] + 0.55f;
        }

        /* Cache cloned materials when distinct meshes (e.g., Left/Right arm) share one
         * FLVER material index but need different decal atlases. */
        std::unordered_map<uint64_t, uint32_t> decal_mat_variants;
        for (size_t mesh_i = 0; mesh_i < flv.meshes.size(); ++mesh_i) {
            const auto& mesh = flv.meshes[mesh_i];
            if (mesh.verts.empty() || mesh.indices.empty()) continue;
            if (mesh.verts.size() > kMaxSceneVerts - scene.vertices.size() ||
                mesh.indices.size() > kMaxSceneIdx - scene.indices.size()) {
                continue;
            }
            const uint32_t v_base = static_cast<uint32_t>(scene.vertices.size());
            const uint32_t i_base = static_cast<uint32_t>(scene.indices.size());

            scene.vertices.reserve(scene.vertices.size() + mesh.verts.size());
            for (const auto& mv : mesh.verts) {
                AcVertex outv{};
                const Mat4& M = (mv.bone_idx < bone_world.size())
                                    ? bone_world[mv.bone_idx]
                                    : mat4_identity();
                xf_point(M, mv.pos, outv.pos);
                xf_vec3_norm(M, mv.normal, outv.normal);
                xf_vec3_norm(M, mv.tangent, outv.tangent);
                outv.tangent[3] = mv.tangent[3];
                /* Convert ACV left-handed FLVER space (+X = AC's left, -Z = AC's forward)
                 * into right-handed world space (-X = AC's left -> viewer's right when viewed
                 * from -Z, matching ACV's in-game Garage orientation). */
                outv.pos[0]     = -outv.pos[0];
                outv.normal[0]  = -outv.normal[0];
                outv.tangent[0] = -outv.tangent[0];
                outv.tangent[3] = -outv.tangent[3];
                outv.uv[0]      = mv.uv[0];
                outv.uv[1]      = mv.uv[1];
                outv.uv1[0]     = mv.uv1[0];
                outv.uv1[1]     = mv.uv1[1];

                expand_bb(full_min, full_max, outv.pos);
                has_full = true;
                if (is_head) {
                    expand_bb(head_min, head_max, outv.pos);
                    has_head = true;
                }
                if (is_head || (is_core && outv.pos[1] >= core_top_y)) {
                    expand_bb(bust_min, bust_max, outv.pos);
                    has_bust = true;
                }
                scene.vertices.push_back(outv);
            }

            scene.indices.reserve(scene.indices.size() + mesh.indices.size());
            /* Mirroring X flips triangle handedness; swap (b, c) to keep CCW outward winding. */
            for (size_t t = 0; t + 2u < mesh.indices.size(); t += 3u) {
                scene.indices.push_back(v_base + mesh.indices[t + 0u]);
                scene.indices.push_back(v_base + mesh.indices[t + 2u]);
                scene.indices.push_back(v_base + mesh.indices[t + 1u]);
            }

            uint32_t mat_idx = mat_base + (mesh.mat_index < n_mats ? mesh.mat_index : 0u);
            if (per_mesh_decal_tex && mesh_i < per_mesh_decal_tex->size() &&
                !scene.materials[mat_idx].is_emissive) {
                const int32_t want_dtex = (*per_mesh_decal_tex)[mesh_i];
                if (want_dtex != scene.materials[mat_idx].decal_tex) {
                    const uint64_t vkey = (static_cast<uint64_t>(mat_idx) << 32) |
                                          static_cast<uint32_t>(want_dtex);
                    auto vit = decal_mat_variants.find(vkey);
                    if (vit != decal_mat_variants.end()) {
                        mat_idx = vit->second;
                    } else {
                        AcMaterial cloned = scene.materials[mat_idx];
                        cloned.decal_tex = want_dtex;
                        const uint32_t new_idx = static_cast<uint32_t>(scene.materials.size());
                        scene.materials.push_back(cloned);
                        decal_mat_variants[vkey] = new_idx;
                        mat_idx = new_idx;
                    }
                }
            }
            AcSubmesh sm;
            sm.vertex_offset  = v_base;
            sm.vertex_count   = static_cast<uint32_t>(mesh.verts.size());
            sm.index_offset   = i_base;
            sm.index_count    = static_cast<uint32_t>(mesh.indices.size());
            sm.material_index = mat_idx;
            scene.submeshes.push_back(sm);
        }
    };

    const std::unordered_map<size_t, std::array<float, 3>> no_ov;
    const float zero3[3] = {0.0f, 0.0f, 0.0f};

    /* 1. LEG (grounded ACV Garage Stance: wide bent-knee combat stance for bipeds/RJs,
     *         feet compensated flat on hangar deck; quad & tank legs stay planted as rigged). */
    ParsedFlver leg_flv;
    std::vector<TpfNamedTexture> leg_tpfs;
    std::vector<Mat4> leg_world;
    bool has_leg = false;
    float leg_kosi[3] = {0.0f, 3.65f, 0.0f};
    {
        AcPartAssetPaths paths;
        if (resolve_ac_part_assets(usrdir, catalog, AcPartSlot::Leg, loadout.leg_id, &paths) &&
            load_part_flver_and_tpf(paths, &leg_flv, &leg_tpfs)) {
            std::unordered_map<size_t, std::array<float, 3>> leg_rot;
            const int l_momo02 = find_bone_by_name(leg_flv, "l_momo_02");
            const int r_momo02 = find_bone_by_name(leg_flv, "r_momo_02");
            const int l_hiza   = find_bone_by_name(leg_flv, "l_hiza");
            const int r_hiza   = find_bone_by_name(leg_flv, "r_hiza");
            const int l_sune   = find_bone_by_name(leg_flv, "l_sune");
            const int l_asik01 = find_bone_by_name(leg_flv, "l_asik_01");
            const int r_asik01 = find_bone_by_name(leg_flv, "r_asik_01");
            const bool is_tank = find_bone_by_name(leg_flv, "kyata_body_01") >= 0;
            const bool is_quad = find_bone_by_name(leg_flv, "lf_leg_01") >= 0 ||
                                 find_bone_by_name(leg_flv, "l_momo2") >= 0;
            const bool is_rj   = !is_tank && !is_quad && l_sune >= 0 &&
                                 leg_flv.bones[static_cast<size_t>(l_sune)].trans[2] > 0.5f;
            const bool is_biped = !is_tank && !is_quad && !is_rj &&
                                  l_momo02 >= 0 && r_momo02 >= 0 && l_hiza >= 0 && r_hiza >= 0;

            if (is_biped) {
                /* Authentic ACV Garage wide A-stance (matched to live Garage Workshop):
                 * broad outward hip splay (~16-20 deg), slight left-forward / right-planted
                 * stagger with matched vertical drop so both soles sit flat on the deck. */
                leg_rot[static_cast<size_t>(l_momo02)] = {  0.26f, -0.14f,  0.28f };
                leg_rot[static_cast<size_t>(l_hiza)]   = { -0.38f,  0.00f,  0.00f };
                if (l_asik01 >= 0) {
                    leg_rot[static_cast<size_t>(l_asik01)] = {  0.12f,  0.00f, -0.28f };
                }
                leg_rot[static_cast<size_t>(r_momo02)] = {  0.16f,  0.16f, -0.34f };
                leg_rot[static_cast<size_t>(r_hiza)]   = { -0.26f,  0.00f,  0.00f };
                if (r_asik01 >= 0) {
                    leg_rot[static_cast<size_t>(r_asik01)] = {  0.10f,  0.00f,  0.34f };
                }
            } else if (is_rj && l_momo02 >= 0 && r_momo02 >= 0 && l_hiza >= 0 && r_hiza >= 0) {
                /* Reverse-joint wide grounded garage stance (already digitigrade in bind pose). */
                leg_rot[static_cast<size_t>(l_momo02)] = { -0.04f, -0.12f,  0.22f };
                leg_rot[static_cast<size_t>(l_hiza)]   = {  0.10f,  0.00f,  0.00f };
                if (l_asik01 >= 0) {
                    leg_rot[static_cast<size_t>(l_asik01)] = { -0.06f,  0.00f, -0.22f };
                }
                leg_rot[static_cast<size_t>(r_momo02)] = { -0.08f,  0.14f, -0.24f };
                leg_rot[static_cast<size_t>(r_hiza)]   = {  0.14f,  0.00f,  0.00f };
                if (r_asik01 >= 0) {
                    leg_rot[static_cast<size_t>(r_asik01)] = { -0.06f,  0.00f,  0.24f };
                }
            }

            compute_bone_world_matrices(leg_flv.bones, zero3, no_ov, leg_rot, nullptr, &leg_world);
            if (!leg_world.empty()) {
                leg_kosi[0] = leg_world[0].m[0][3];
                leg_kosi[1] = leg_world[0].m[1][3];
                leg_kosi[2] = leg_world[0].m[2][3];
            }
            int32_t leg_decal_tex = -1;
            if (!loadout.part_decals[4].empty()) {
                std::vector<Mat4> leg_bind;
                compute_bone_world_matrices(leg_flv.bones, zero3, no_ov, no_ov, nullptr, &leg_bind);
                std::vector<uint8_t> all_meshes(leg_flv.meshes.size(), 1u);
                AcTextureRgba atlas;
                if (bake_part_decal_atlas(usrdir, loadout, leg_flv, leg_bind, 0, all_meshes,
                                          loadout.part_decals[4], &decal_emblem_cache,
                                          &decal_emblem_state, &atlas)) {
                    leg_decal_tex = static_cast<int32_t>(scene.textures.size());
                    scene.textures.push_back(std::move(atlas));
                }
            }
            append_part(leg_flv, leg_tpfs, leg_world, loadout.leg_paint, false, false, leg_decal_tex);
            has_leg = true;
        }
    }

    /* 2. CORE (attached to leg kosi socket, upright heroic Garage posture) */
    const float core_pose_rx = -0.02f;
    const float core_pose_ry = -0.06f;
    ParsedFlver core_flv;
    std::vector<TpfNamedTexture> core_tpfs;
    std::vector<Mat4> core_world;
    bool has_core = false;
    float core_offset[3] = {0.0f, 0.0f, 0.0f};
    {
        AcPartAssetPaths paths;
        if (resolve_ac_part_assets(usrdir, catalog, AcPartSlot::Core, loadout.core_id, &paths) &&
            load_part_flver_and_tpf(paths, &core_flv, &core_tpfs)) {
            std::unordered_map<size_t, std::array<float, 3>> core_rot;
            if (!core_flv.bones.empty()) {
                core_rot[0u] = { core_pose_rx, core_pose_ry, 0.0f };
                if (has_leg) {
                    core_offset[0] = leg_kosi[0] - core_flv.bones[0].trans[0];
                    core_offset[1] = leg_kosi[1] - core_flv.bones[0].trans[1];
                    core_offset[2] = leg_kosi[2] - core_flv.bones[0].trans[2];
                }
            }
            compute_bone_world_matrices(core_flv.bones, core_offset, no_ov, core_rot, nullptr, &core_world);
            int32_t core_decal_tex = -1;
            if (!loadout.part_decals[1].empty()) {
                std::vector<Mat4> core_bind;
                compute_bone_world_matrices(core_flv.bones, zero3, no_ov, no_ov, nullptr, &core_bind);
                std::vector<uint8_t> all_meshes(core_flv.meshes.size(), 1u);
                AcTextureRgba atlas;
                if (bake_part_decal_atlas(usrdir, loadout, core_flv, core_bind, 0, all_meshes,
                                          loadout.part_decals[1], &decal_emblem_cache,
                                          &decal_emblem_state, &atlas)) {
                    core_decal_tex = static_cast<int32_t>(scene.textures.size());
                    scene.textures.push_back(std::move(atlas));
                }
            }
            append_part(core_flv, core_tpfs, core_world, loadout.core_paint, false, true, core_decal_tex);
            has_core = true;
        }
    }

    /* 3. HEAD (attached to posed core dummy tag 4, counter-turned cleanly toward viewer) */
    {
        AcPartAssetPaths paths;
        ParsedFlver head_flv;
        std::vector<TpfNamedTexture> head_tpfs;
        if (resolve_ac_part_assets(usrdir, catalog, AcPartSlot::Head, loadout.head_id, &paths) &&
            load_part_flver_and_tpf(paths, &head_flv, &head_tpfs)) {
            std::unordered_map<size_t, std::array<float, 3>> head_ov;
            std::unordered_map<size_t, std::array<float, 3>> head_rot;
            Mat4 head_sock = mat4_identity();
            bool use_sock = has_core && !head_flv.bones.empty() &&
                            find_dummy_world_mat(core_flv, core_world, 4u, &head_sock);
            if (!head_flv.bones.empty()) {
                if (use_sock) {
                    head_ov[0u] = { 0.0f, 0.0f, 0.0f };
                }
                head_rot[0u] = { -0.03f, 0.10f, 0.0f };
            }
            float head_off[3] = { core_offset[0], core_offset[1], core_offset[2] };
            std::vector<Mat4> head_world;
            compute_bone_world_matrices(head_flv.bones, use_sock ? nullptr : head_off,
                                        head_ov, head_rot, use_sock ? &head_sock : nullptr, &head_world);
            int32_t head_decal_tex = -1;
            if (!loadout.part_decals[0].empty()) {
                std::vector<Mat4> head_bind;
                compute_bone_world_matrices(head_flv.bones, zero3, no_ov, no_ov, nullptr, &head_bind);
                std::vector<uint8_t> all_meshes(head_flv.meshes.size(), 1u);
                AcTextureRgba atlas;
                if (bake_part_decal_atlas(usrdir, loadout, head_flv, head_bind, 0, all_meshes,
                                          loadout.part_decals[0], &decal_emblem_cache,
                                          &decal_emblem_state, &atlas)) {
                    head_decal_tex = static_cast<int32_t>(scene.textures.size());
                    scene.textures.push_back(std::move(atlas));
                }
            }
            append_part(head_flv, head_tpfs, head_world, loadout.head_paint, true, false,
                        head_decal_tex, nullptr, loadout.head_extra_rgba);
        }
    }

    /* 4. ARMS (l_kata -> core dummy tag 5, r_kata -> core dummy tag 6,
     *          matched to ACV's authentic Garage Workshop stance: shoulder armor blocks
     *          (l_shoul / r_shoul under arm01) stay upright and proud above the biceps,
     *          upper arms drop cleanly down-and-outward, and elbows bend horizontally
     *          outward-forward holding both weapons level across the silhouette). */
    ParsedFlver arm_flv;
    std::vector<TpfNamedTexture> arm_tpfs;
    std::vector<Mat4> arm_world;
    bool has_arm = false;
    {
        AcPartAssetPaths paths;
        if (resolve_ac_part_assets(usrdir, catalog, AcPartSlot::Arm, loadout.arm_id, &paths) &&
            load_part_flver_and_tpf(paths, &arm_flv, &arm_tpfs)) {
            std::unordered_map<size_t, std::array<float, 3>> arm_ov;
            std::unordered_map<size_t, std::array<float, 3>> arm_rot;
            float sock_l[3] = {0, 0, 0}, sock_r[3] = {0, 0, 0};
            const int l_kata  = find_bone_by_name(arm_flv, "l_kata");
            const int r_kata  = find_bone_by_name(arm_flv, "r_kata");
            const int l_arm01 = find_bone_by_name(arm_flv, "l_arm01");
            const int r_arm01 = find_bone_by_name(arm_flv, "r_arm01");
            const int l_arm02 = find_bone_by_name(arm_flv, "l_arm02");
            const int r_arm02 = find_bone_by_name(arm_flv, "r_arm02");
            const int l_arm04 = find_bone_by_name(arm_flv, "l_arm04");
            const int r_arm04 = find_bone_by_name(arm_flv, "r_arm04");
            if (has_core && l_kata >= 0 && find_dummy_world_pos(core_flv, core_world, 5u, sock_l)) {
                arm_ov[static_cast<size_t>(l_kata)] = { sock_l[0], sock_l[1], sock_l[2] };
                arm_rot[static_cast<size_t>(l_kata)] = {
                    core_pose_rx + (l_arm02 < 0 ? -0.25f : 0.0f),
                    core_pose_ry + (l_arm02 < 0 ? -0.35f : 0.0f), 0.0f
                };
            }
            if (has_core && r_kata >= 0 && find_dummy_world_pos(core_flv, core_world, 6u, sock_r)) {
                arm_ov[static_cast<size_t>(r_kata)] = { sock_r[0], sock_r[1], sock_r[2] };
                arm_rot[static_cast<size_t>(r_kata)] = {
                    core_pose_rx + (r_arm02 < 0 ? -0.22f : 0.0f),
                    core_pose_ry + (r_arm02 < 0 ?  0.38f : 0.0f), 0.0f
                };
            }
            /* Tilt shoulder mounts slightly forward so l_shoul / r_shoul cap the biceps
             * cleanly just like ACV's Garage Workshop stance. */
            if (l_arm01 >= 0) arm_rot[static_cast<size_t>(l_arm01)] = { -0.16f, -0.06f,  0.06f };
            if (r_arm01 >= 0) arm_rot[static_cast<size_t>(r_arm01)] = { -0.16f,  0.06f, -0.06f };
            /* Upper arms drop cleanly ~70 deg down & slightly out under the shoulder armor. */
            if (l_arm02 >= 0) arm_rot[static_cast<size_t>(l_arm02)] = { -1.24f, -0.16f,  0.10f };
            if (r_arm02 >= 0) arm_rot[static_cast<size_t>(r_arm02)] = { -1.16f,  0.18f, -0.12f };
            /* Elbows raise forearms horizontally at waist-to-chest height, aimed outward-forward. */
            if (l_arm04 >= 0) arm_rot[static_cast<size_t>(l_arm04)] = {  1.16f, -0.34f,  0.00f };
            if (r_arm04 >= 0) arm_rot[static_cast<size_t>(r_arm04)] = {  1.08f,  0.38f,  0.00f };

            float arm_fallback_off[3] = {
                core_offset[0],
                core_offset[1] + (has_core && !core_flv.bones.empty() ? core_flv.bones[0].trans[1] : 3.6f),
                core_offset[2]
            };
            compute_bone_world_matrices(arm_flv.bones, arm_ov.empty() ? arm_fallback_off : zero3,
                                        arm_ov, arm_rot, nullptr, &arm_world);
            std::vector<int32_t> arm_mesh_decals(arm_flv.meshes.size(), -1);
            if (!loadout.part_decals[2].empty() || !loadout.part_decals[3].empty()) {
                std::vector<Mat4> arm_bind;
                compute_bone_world_matrices(arm_flv.bones, zero3, no_ov, no_ov, nullptr, &arm_bind);
                std::vector<uint8_t> r_mask(arm_flv.meshes.size(), 0u);
                std::vector<uint8_t> l_mask(arm_flv.meshes.size(), 0u);
                for (size_t mi = 0; mi < arm_flv.meshes.size(); ++mi) {
                    if (classify_arm_mesh_side(arm_flv, arm_flv.meshes[mi]) == 0) {
                        r_mask[mi] = 1u;
                    } else {
                        l_mask[mi] = 1u;
                    }
                }
                int32_t arm_r_tex = -1, arm_l_tex = -1;
                if (!loadout.part_decals[2].empty()) {
                    AcTextureRgba atlas;
                    const int r_base = (r_kata >= 0) ? r_kata : 0;
                    if (bake_part_decal_atlas(usrdir, loadout, arm_flv, arm_bind, r_base, r_mask,
                                              loadout.part_decals[2], &decal_emblem_cache,
                                              &decal_emblem_state, &atlas)) {
                        arm_r_tex = static_cast<int32_t>(scene.textures.size());
                        scene.textures.push_back(std::move(atlas));
                    }
                }
                if (!loadout.part_decals[3].empty()) {
                    AcTextureRgba atlas;
                    const int l_base = (l_kata >= 0) ? l_kata : 0;
                    if (bake_part_decal_atlas(usrdir, loadout, arm_flv, arm_bind, l_base, l_mask,
                                              loadout.part_decals[3], &decal_emblem_cache,
                                              &decal_emblem_state, &atlas)) {
                        arm_l_tex = static_cast<int32_t>(scene.textures.size());
                        scene.textures.push_back(std::move(atlas));
                    }
                }
                for (size_t mi = 0; mi < arm_flv.meshes.size(); ++mi) {
                    arm_mesh_decals[mi] = r_mask[mi] ? arm_r_tex : arm_l_tex;
                }
            }
            append_part(arm_flv, arm_tpfs, arm_world, loadout.arm_paint, false, false,
                        -1, &arm_mesh_decals);
            has_arm = true;
        }
    }

    /* 5. HAND WEAPONS (full 4x4 socket transform so weapons rotate with posed forearms!) */
    auto attach_weapon = [&](AcPartSlot slot, uint16_t pid, const AcPartPaint& paint,
                             uint8_t dummy_tag, const char* fallback_bone) {
        if (!has_arm || pid == 0u) return;
        AcPartAssetPaths paths;
        ParsedFlver wep_flv;
        std::vector<TpfNamedTexture> wep_tpfs;
        if (!resolve_ac_part_assets(usrdir, catalog, slot, pid, &paths) ||
            !load_part_flver_and_tpf(paths, &wep_flv, &wep_tpfs)) {
            return;
        }
        Mat4 sock_m = mat4_identity();
        bool ok = find_dummy_world_mat(arm_flv, arm_world, dummy_tag, &sock_m);
        if (!ok) {
            const int bi = find_bone_by_name(arm_flv, fallback_bone);
            if (bi >= 0 && static_cast<size_t>(bi) < arm_world.size()) {
                sock_m = arm_world[static_cast<size_t>(bi)];
                ok = true;
            }
        }
        if (!ok) return;
        std::vector<Mat4> wep_world;
        compute_bone_world_matrices(wep_flv.bones, nullptr, no_ov, no_ov, &sock_m, &wep_world);
        append_part(wep_flv, wep_tpfs, wep_world, paint, false, false);
    };
    attach_weapon(AcPartSlot::HandR, loadout.hand_r_id, loadout.hand_r_paint, 3u, "r_armhand");
    attach_weapon(AcPartSlot::HandL, loadout.hand_l_id, loadout.hand_l_paint, 1u, "l_armhand");

    /* 6. BOOSTER (attached to posed core dummy tag 50 with full orientation) */
    if (has_core && loadout.booster_id != 0u) {
        AcPartAssetPaths paths;
        ParsedFlver bs_flv;
        std::vector<TpfNamedTexture> bs_tpfs;
        Mat4 bs_sock = mat4_identity();
        if (find_dummy_world_mat(core_flv, core_world, 50u, &bs_sock) &&
            resolve_ac_part_assets(usrdir, catalog, AcPartSlot::Booster, loadout.booster_id, &paths) &&
            load_part_flver_and_tpf(paths, &bs_flv, &bs_tpfs)) {
            std::unordered_map<size_t, std::array<float, 3>> bs_ov;
            if (!bs_flv.bones.empty()) {
                bs_ov[0u] = { 0.0f, 0.0f, 0.0f };
            }
            std::vector<Mat4> bs_world;
            compute_bone_world_matrices(bs_flv.bones, nullptr, bs_ov, no_ov, &bs_sock, &bs_world);
            append_part(bs_flv, bs_tpfs, bs_world, loadout.booster_paint, false, false);
        }
    }

    if (!has_full || !scene.valid()) {
        if (err) *err = "No AC parts could be loaded from USRDIR";
        return false;
    }

    for (int k = 0; k < 3; ++k) {
        scene.full_bb_min[k] = full_min[k];
        scene.full_bb_max[k] = full_max[k];
    }
    if (has_bust) {
        for (int k = 0; k < 3; ++k) {
            scene.bust_bb_min[k] = bust_min[k];
            scene.bust_bb_max[k] = bust_max[k];
        }
        scene.has_bust_bb = true;
    } else {
        /* Fallback bust box: upper 35% of full AC bounding box. */
        const float h = full_max[1] - full_min[1];
        scene.bust_bb_min[0] = full_min[0] * 0.6f;
        scene.bust_bb_max[0] = full_max[0] * 0.6f;
        scene.bust_bb_min[1] = full_max[1] - h * 0.35f;
        scene.bust_bb_max[1] = full_max[1];
        scene.bust_bb_min[2] = full_min[2] * 0.6f;
        scene.bust_bb_max[2] = full_max[2] * 0.6f;
        scene.has_bust_bb = true;
    }

    if (has_head) {
        scene.head_center[0] = 0.5f * (head_min[0] + head_max[0]);
        /* Anchor vertical headshot center near the neck/visor (above head_min[1]) so tall
         * antennae or radar crests don't push an AC lower in the Hub portrait than flat heads. */
        const float dy = head_max[1] - head_min[1];
        scene.head_center[1] = head_min[1] + std::min(0.42f, dy * 0.45f);
        scene.head_center[2] = 0.5f * (head_min[2] + head_max[2]);
        const float dx = head_max[0] - head_min[0];
        const float dz = head_max[2] - head_min[2];
        scene.head_radius = std::max(0.45f, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz));
    } else {
        for (int k = 0; k < 3; ++k) {
            scene.head_center[k] = 0.5f * (scene.bust_bb_min[k] + scene.bust_bb_max[k]);
        }
        scene.head_radius = 0.85f;
    }

    *out = std::move(scene);
    return true;
}

} /* namespace acv */

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif
/*
 * OveredV Cross-Platform Dynamic Unicode / CJK Font Atlas Implementation (#47)
 */

#include "acv_cjk_font.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  ifdef _MSC_VER
#    pragma comment(lib, "gdi32.lib")
#  endif
#else
#  include <dirent.h>
#  include <fcntl.h>
#  include <pthread.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wunused-function"
#  pragma clang diagnostic ignored "-Wsign-compare"
#  pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#  pragma clang diagnostic ignored "-Wdouble-promotion"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wsign-compare"
#elif defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable: 4100 4244 4267 4456 4457 4701 4702)
#endif

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

#define ACV_CJK_HASH_SIZE 4096
#define ACV_CJK_MAX_FACES 4
#define ACV_CJK_MAX_BLOBS 3

/* Exact copy of g_acv_font_adv16[95] (ASCII 32..126) from port/acv_font.h so
 * acv_cjk_measure_utf8 matches acv_ui_text_width bit-for-bit without duplicating
 * the 97 KB SDF bitmap array across translation units. */
static const uint16_t s_acv_ascii_adv16[95] = {
     53,  51,  90, 115, 115, 180, 159,  49,  69,  69,  95, 110,
     51,  86,  51, 111, 122,  96, 108, 109, 117, 111, 117,  98,
    121, 116,  51,  51, 109, 109, 109, 100, 218, 124, 131, 121,
    138, 113, 104, 136, 143,  63,  67, 131, 108, 167, 143, 147,
    126, 147, 130, 119, 113, 140, 120, 179, 120, 122, 114,  69,
    111,  69, 117, 111,  69, 116, 126, 102, 126, 117,  74, 115,
    123,  59,  60, 114,  63, 180, 123, 125, 126, 126,  84, 101,
     80, 122, 108, 157, 107, 108,  95,  69,  83,  69, 107,
};

typedef struct AcvFontBlob {
    const uint8_t* data;
    size_t         size;
    int            is_mmap;
    char           path[512];
} AcvFontBlob;

typedef struct AcvStbFace {
    stbtt_fontinfo info;
    float          scale;
    int            ascent;
    int            descent;
    int            subfont_idx;
    int            blob_idx;
} AcvStbFace;

typedef struct AcvCjkCache {
#ifdef _WIN32
    int              gdi_ready;
    HDC              hdc;
    HBITMAP          dib;
    HBITMAP          old_bmp;
    HFONT            font_primary;
    HFONT            font_fallback;
    HFONT            old_font;
    uint32_t*        dib_bits;
#endif
    int              ready;
    AcvFontBlob      blobs[ACV_CJK_MAX_BLOBS];
    int              blob_count;
    AcvStbFace       faces[ACV_CJK_MAX_FACES];
    int              face_count;
    char             locale_hint[16];
    char             backend_desc[640];

    uint32_t*        atlas_rgba; /* ACV_CJK_TEX_W * ACV_CJK_TEX_H */
    uint8_t          alpha_lut[256];
    uint32_t         slot_cp[ACV_CJK_MAX_SLOTS];
    AcvCjkGlyph      slot_glyph[ACV_CJK_MAX_SLOTS];
    int              hash_slot[ACV_CJK_HASH_SIZE];
    int              next_slot;
    uint32_t         ver;
    uint32_t         row_ver[ACV_CJK_ROWS];
} AcvCjkCache;

static AcvCjkCache g_acv_cjk;
#ifdef _WIN32
static INIT_ONCE        s_acv_cjk_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION s_acv_cjk_mtx;
static void acv_cjk_lock(void)   { EnterCriticalSection(&s_acv_cjk_mtx); }
static void acv_cjk_unlock(void) { LeaveCriticalSection(&s_acv_cjk_mtx); }
#else
static pthread_once_t   s_acv_cjk_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t  s_acv_cjk_mtx  = PTHREAD_MUTEX_INITIALIZER;
static void acv_cjk_lock(void)   { pthread_mutex_lock(&s_acv_cjk_mtx); }
static void acv_cjk_unlock(void) { pthread_mutex_unlock(&s_acv_cjk_mtx); }
#endif

static uint16_t acv_be16(const uint8_t* p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t acv_be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

/* Validate sfnt table directory bounds before passing untrusted/corrupt files to stb_truetype. */
static int acv_validate_sfnt_bounds(const uint8_t* data, size_t len, uint32_t offset)
{
    if (!data || len < 64u || offset >= len || (len - offset) < 12u) return 0;
    const uint32_t sfnt_ver = acv_be32(data + offset);
    if (sfnt_ver != 0x00010000u &&
        sfnt_ver != 0x4F54544Fu && /* 'OTTO' */
        sfnt_ver != 0x74727565u) { /* 'true' */
        return 0;
    }
    const uint16_t num_tables = acv_be16(data + offset + 4u);
    if (num_tables == 0u || num_tables > 128u) return 0;
    const size_t dir_end = (size_t)offset + 12u + (size_t)num_tables * 16u;
    if (dir_end > len) return 0;
    int has_cmap = 0;
    for (uint16_t i = 0; i < num_tables; ++i) {
        const uint8_t* rec = data + offset + 12u + (size_t)i * 16u;
        const uint32_t tag  = acv_be32(rec);
        const uint32_t toff = acv_be32(rec + 8u);
        const uint32_t tlen = acv_be32(rec + 12u);
        if ((size_t)toff > len || (size_t)tlen > (len - (size_t)toff)) return 0;
        if (tag == 0x636D6170u) has_cmap = 1; /* 'cmap' */
    }
    return has_cmap;
}

static char acv_ascii_low(char ch)
{
    return (ch >= 'A' && ch <= 'Z') ? (char)(ch + ('a' - 'A')) : ch;
}

static int acv_str_contains_ci(const char* hay, const char* needle)
{
    if (!hay || !needle || !*needle) return 0;
    const size_t nl = strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nl && p[i] && acv_ascii_low(p[i]) == acv_ascii_low(needle[i])) ++i;
        if (i == nl) return 1;
    }
    return 0;
}

/* Extract ASCII family/full name from a validated sfnt 'name' table for .ttc ranking. */
static void acv_extract_sfnt_ascii_name(const uint8_t* data, size_t len, uint32_t offset,
                                        char* out_name, size_t out_cap)
{
    if (!out_name || out_cap == 0) return;
    out_name[0] = '\0';
    const uint16_t num_tables = acv_be16(data + offset + 4u);
    uint32_t name_off = 0, name_len = 0;
    for (uint16_t i = 0; i < num_tables; ++i) {
        const uint8_t* rec = data + offset + 12u + (size_t)i * 16u;
        if (acv_be32(rec) == 0x6E616D65u) { /* 'name' */
            name_off = acv_be32(rec + 8u);
            name_len = acv_be32(rec + 12u);
            break;
        }
    }
    if (!name_off || name_len < 6u || (size_t)name_off + (size_t)name_len > len) return;
    const uint8_t* nt = data + name_off;
    const uint16_t count   = acv_be16(nt + 2u);
    const uint16_t str_off = acv_be16(nt + 4u);
    if ((size_t)6u + (size_t)count * 12u > (size_t)name_len) return;

    for (uint16_t r = 0; r < count; ++r) {
        const uint8_t* nr = nt + 6u + (size_t)r * 12u;
        const uint16_t pid  = acv_be16(nr + 0u);
        const uint16_t nid  = acv_be16(nr + 6u);
        const uint16_t slen = acv_be16(nr + 8u);
        const uint16_t soff = acv_be16(nr + 10u);
        if (nid != 4u && nid != 1u) continue;
        if ((size_t)str_off + (size_t)soff + (size_t)slen > (size_t)name_len) continue;
        const uint8_t* s = nt + str_off + soff;
        size_t w = 0;
        if (pid == 3u && (slen % 2u) == 0u) {
            for (uint16_t b = 0; b + 1u < slen && w + 1u < out_cap; b += 2u) {
                if (s[b] == 0u && s[b + 1u] >= 32u && s[b + 1u] < 127u) {
                    out_name[w++] = (char)s[b + 1u];
                }
            }
        } else if (pid == 1u) {
            for (uint16_t b = 0; b < slen && w + 1u < out_cap; ++b) {
                if (s[b] >= 32u && s[b] < 127u) out_name[w++] = (char)s[b];
            }
        }
        if (w > 0u) {
            out_name[w] = '\0';
            if (nid == 4u) return;
        }
    }
}

static int acv_score_ttc_subfont(const char* family, const char* locale_hint)
{
    int score = 10;
    if (acv_str_contains_ci(family, "Mono")) score -= 50;
    const char* loc = (locale_hint && *locale_hint) ? locale_hint : "zh-CN";
    if (acv_str_contains_ci(loc, "ja")) {
        if (acv_str_contains_ci(family, " JP") || acv_str_contains_ci(family, "Japan")) score += 40;
        else if (acv_str_contains_ci(family, " SC")) score += 20;
    } else if (acv_str_contains_ci(loc, "ko")) {
        if (acv_str_contains_ci(family, " KR") || acv_str_contains_ci(family, "Korea")) score += 40;
        else if (acv_str_contains_ci(family, " SC")) score += 20;
    } else if (acv_str_contains_ci(loc, "tw") || acv_str_contains_ci(loc, "hk")) {
        if (acv_str_contains_ci(family, " TC") || acv_str_contains_ci(family, " HK")) score += 40;
        else if (acv_str_contains_ci(family, " SC")) score += 25;
    } else {
        /* Default CJK ranking favors Simplified Chinese (SC) proportional UI face first. */
        if (acv_str_contains_ci(family, " SC") || acv_str_contains_ci(family, "Simplified") ||
            acv_str_contains_ci(family, "CN")) {
            score += 40;
        } else if (acv_str_contains_ci(family, " JP")) {
            score += 20;
        } else if (acv_str_contains_ci(family, " TC")) {
            score += 15;
        }
    }
    return score;
}

static void acv_cjk_reset_glyphs_locked(AcvCjkCache* c)
{
    for (int i = 0; i < ACV_CJK_HASH_SIZE; ++i) c->hash_slot[i] = -1;
    memset(c->slot_cp, 0, sizeof(c->slot_cp));
    memset(c->slot_glyph, 0, sizeof(c->slot_glyph));
    if (c->atlas_rgba) {
        memset(c->atlas_rgba, 0, (size_t)ACV_CJK_TEX_W * (size_t)ACV_CJK_TEX_H * sizeof(uint32_t));
    }
    c->next_slot = 1;
    c->ver++;
    for (int r = 0; r < ACV_CJK_ROWS; ++r) c->row_ver[r] = c->ver;
}

static int acv_cjk_register_blob_faces_locked(AcvCjkCache* c, int blob_idx)
{
    if (blob_idx < 0 || blob_idx >= c->blob_count) return 0;
    const AcvFontBlob* b = &c->blobs[blob_idx];
    uint32_t offsets[16];
    int      sub_ids[16];
    int      scores[16];
    int      cand_n = 0;

    if (b->size >= 16u && acv_be32(b->data) == 0x74746366u) { /* 'ttcf' */
        const uint32_t num = acv_be32(b->data + 8u);
        if (num == 0u || num > 64u || (size_t)12u + (size_t)num * 4u > b->size) return 0;
        const uint32_t lim = num < 16u ? num : 16u;
        for (uint32_t i = 0; i < lim; ++i) {
            const uint32_t off = acv_be32(b->data + 12u + i * 4u);
            if (!acv_validate_sfnt_bounds(b->data, b->size, off)) continue;
            char fam[128];
            acv_extract_sfnt_ascii_name(b->data, b->size, off, fam, sizeof(fam));
            offsets[cand_n] = off;
            sub_ids[cand_n] = (int)i;
            scores[cand_n]  = acv_score_ttc_subfont(fam, c->locale_hint);
            cand_n++;
        }
        /* Sort candidates descending by locale score (stable selection sort). */
        for (int i = 0; i < cand_n; ++i) {
            int best = i;
            for (int j = i + 1; j < cand_n; ++j) {
                if (scores[j] > scores[best]) best = j;
            }
            if (best != i) {
                uint32_t to = offsets[i]; offsets[i] = offsets[best]; offsets[best] = to;
                int ti = sub_ids[i]; sub_ids[i] = sub_ids[best]; sub_ids[best] = ti;
                int ts = scores[i];  scores[i]  = scores[best];  scores[best]  = ts;
            }
        }
        /* Keep at most 2 subfonts from a single .ttc (primary locale + fallback variant). */
        if (cand_n > 2) cand_n = 2;
    } else {
        if (!acv_validate_sfnt_bounds(b->data, b->size, 0u)) return 0;
        offsets[0] = 0u;
        sub_ids[0] = 0;
        cand_n = 1;
    }

    int added = 0;
    for (int i = 0; i < cand_n && c->face_count < ACV_CJK_MAX_FACES; ++i) {
        AcvStbFace face;
        memset(&face, 0, sizeof(face));
        if (!stbtt_InitFont(&face.info, b->data, (int)offsets[i])) continue;
        face.scale = stbtt_ScaleForPixelHeight(&face.info, (float)ACV_CJK_FONT_PX);
        if (!(face.scale > 0.0f)) continue;
        stbtt_GetFontVMetrics(&face.info, &face.ascent, &face.descent, NULL);
        face.subfont_idx = sub_ids[i];
        face.blob_idx    = blob_idx;
        c->faces[c->face_count++] = face;
        added++;
    }
    return added;
}

static int acv_cjk_load_blob_locked(AcvCjkCache* c, const char* path)
{
    if (!path || !*path || c->blob_count >= ACV_CJK_MAX_BLOBS) return 0;
    for (int i = 0; i < c->blob_count; ++i) {
        if (strcmp(c->blobs[i].path, path) == 0) return 1;
    }

    AcvFontBlob blob;
    memset(&blob, 0, sizeof(blob));
#ifndef _WIN32
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 64 || st.st_size > (128 * 1024 * 1024)) {
        close(fd);
        return 0;
    }
    void* mapped = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (mapped == MAP_FAILED || !mapped) return 0;
    blob.data    = (const uint8_t*)mapped;
    blob.size    = (size_t)st.st_size;
    blob.is_mmap = 1;
#else
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long sz = ftell(f);
    if (sz < 64 || sz > (128L * 1024L * 1024L) || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);
    blob.data    = buf;
    blob.size    = (size_t)sz;
    blob.is_mmap = 0;
#endif
    snprintf(blob.path, sizeof(blob.path), "%s", path);
    const int idx = c->blob_count;
    c->blobs[c->blob_count++] = blob;
    const int added = acv_cjk_register_blob_faces_locked(c, idx);
    if (added <= 0) {
#ifndef _WIN32
        munmap((void*)blob.data, blob.size);
#else
        free((void*)blob.data);
#endif
        c->blob_count--;
        return 0;
    }
    if (c->backend_desc[0] == '\0') {
        snprintf(c->backend_desc, sizeof(c->backend_desc),
                 "stb_truetype:%s[%d]", path, c->faces[0].subfont_idx);
    }
    return 1;
}

#ifndef _WIN32
static void acv_cjk_try_portable_fonts_dir(AcvCjkCache* c, const char* dir_path)
{
    if (!dir_path || !*dir_path || c->blob_count >= ACV_CJK_MAX_BLOBS) return;
    DIR* d = opendir(dir_path);
    if (!d) return;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && c->blob_count < ACV_CJK_MAX_BLOBS) {
        if (ent->d_name[0] == '.') continue;
        if (acv_str_contains_ci(ent->d_name, ".ttc") ||
            acv_str_contains_ci(ent->d_name, ".ttf") ||
            acv_str_contains_ci(ent->d_name, ".otf")) {
            char full[1024];
            snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
            (void)acv_cjk_load_blob_locked(c, full);
        }
    }
    closedir(d);
}

/* Safe shell-free fc-match query (fork + execve, zero /bin/sh invocation) for
 * non-FHS Linux setups (NixOS, Guix, Flatpak, custom ~/.local/share/fonts). */
static int acv_cjk_query_fcmatch(char* out_path, size_t cap)
{
    if (!out_path || cap < 8u) return 0;
    out_path[0] = '\0';
    if (access("/usr/bin/fc-match", X_OK) != 0) return 0;
    int pfd[2];
    if (pipe(pfd) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return 0;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pfd[1]);
        char arg0[] = "fc-match";
        char arg1[] = "sans-serif:lang=zh-cn";
        char arg2[] = "-f";
        char arg3[] = "%{file}";
        char* const argv[] = { arg0, arg1, arg2, arg3, NULL };
        execv("/usr/bin/fc-match", argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t total = 0;
    while (total + 1u < cap) {
        ssize_t n = read(pfd[0], out_path + total, cap - 1u - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(pfd[0]);
    int status = 0;
    (void)waitpid(pid, &status, 0);
    while (total > 0u && (out_path[total - 1u] == '\n' || out_path[total - 1u] == '\r' || out_path[total - 1u] == ' ')) {
        total--;
    }
    out_path[total] = '\0';
    return (total > 1u && out_path[0] == '/') ? 1 : 0;
}
#endif

static void acv_cjk_do_init(void)
{
    AcvCjkCache* c = &g_acv_cjk;
#ifdef _WIN32
    InitializeCriticalSection(&s_acv_cjk_mtx);
#endif
    snprintf(c->locale_hint, sizeof(c->locale_hint), "zh-CN");
    c->ver = 1;
    c->next_slot = 1;
    for (int i = 0; i < ACV_CJK_HASH_SIZE; ++i) c->hash_slot[i] = -1;
    for (int r = 0; r < ACV_CJK_ROWS; ++r) c->row_ver[r] = 1;
    for (int i = 0; i < 256; ++i) {
        double n = (double)i / 255.0;
        double g = pow(n, 0.82);
        int v = (int)(g * 255.0 + 0.5);
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        c->alpha_lut[i] = (uint8_t)v;
    }

    c->atlas_rgba = (uint32_t*)calloc((size_t)ACV_CJK_TEX_W * (size_t)ACV_CJK_TEX_H, sizeof(uint32_t));
    if (!c->atlas_rgba) return;

    const char* env_font = getenv("OVEREDV_CJK_FONT");
    if (env_font && *env_font) {
        (void)acv_cjk_load_blob_locked(c, env_font);
    }

#ifdef _WIN32
    c->hdc = CreateCompatibleDC(NULL);
    if (c->hdc) {
        BITMAPINFO bmi;
        memset(&bmi, 0, sizeof(bmi));
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = ACV_CJK_CELL;
        bmi.bmiHeader.biHeight      = -ACV_CJK_CELL; /* top-down */
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = NULL;
        c->dib = CreateDIBSection(c->hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (c->dib && bits) {
            c->dib_bits = (uint32_t*)bits;
            c->old_bmp  = (HBITMAP)SelectObject(c->hdc, c->dib);
            static const wchar_t* const kWinFaces[] = {
                L"Microsoft YaHei UI",
                L"Microsoft YaHei",
                L"SimHei",
                L"Meiryo UI",
                L"Malgun Gothic",
                L"Segoe UI",
                NULL
            };
            char chosen_ascii[64] = "Segoe UI";
            for (int i = 0; kWinFaces[i] != NULL; ++i) {
                HFONT hf = CreateFontW(
                    -ACV_CJK_FONT_PX, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                    ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, kWinFaces[i]);
                if (hf) {
                    HFONT prev = (HFONT)SelectObject(c->hdc, hf);
                    wchar_t actual[64] = {0};
                    GetTextFaceW(c->hdc, 63, actual);
                    if (_wcsicmp(actual, kWinFaces[i]) == 0 || kWinFaces[i + 1] == NULL) {
                        c->font_primary = hf;
                        c->old_font     = prev;
                        WideCharToMultiByte(CP_UTF8, 0, actual[0] ? actual : kWinFaces[i],
                                            -1, chosen_ascii, (int)sizeof(chosen_ascii), NULL, NULL);
                        break;
                    }
                    SelectObject(c->hdc, prev);
                    DeleteObject(hf);
                }
            }
            c->font_fallback = CreateFontW(
                -ACV_CJK_FONT_PX, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Symbol");
            if (c->font_primary) {
                SetBkMode(c->hdc, OPAQUE);
                SetBkColor(c->hdc, RGB(0, 0, 0));
                SetTextColor(c->hdc, RGB(255, 255, 255));
                c->gdi_ready = 1;
                if (c->backend_desc[0] == '\0') {
                    snprintf(c->backend_desc, sizeof(c->backend_desc), "win32_gdi:%s", chosen_ascii);
                }
            }
        }
    }
    c->ready = (c->face_count > 0 || c->gdi_ready) ? 1 : 0;
#else
    /* 1. Optional portable <exe_dir>/fonts or <data_dir>/fonts drop-in directory. */
    {
        char exe_link[512];
        ssize_t n = readlink("/proc/self/exe", exe_link, sizeof(exe_link) - 1);
        if (n > 0) {
            exe_link[n] = '\0';
            char* slash = strrchr(exe_link, '/');
            if (slash) {
                *slash = '\0';
                char pdir[600];
                snprintf(pdir, sizeof(pdir), "%s/fonts", exe_link);
                acv_cjk_try_portable_fonts_dir(c, pdir);
            }
        }
        const char* sr = getenv("PS3_SAVEDATA_ROOT");
        if (sr && *sr) {
            char pdir[600];
            snprintf(pdir, sizeof(pdir), "%s/../../fonts", sr);
            acv_cjk_try_portable_fonts_dir(c, pdir);
        }
    }

    /* 2. Well-known SteamOS / Arch / Ubuntu / Debian / Fedora / openSUSE CJK fonts. */
    static const char* const kCjkPaths[] = {
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-sans-cjk-ttc-fonts/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansSC-Regular.otf",
        "/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf",
        "/usr/share/fonts/adobe-source-han-sans/SourceHanSansCN-Regular.otf",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/wqy-microhei/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        NULL
    };
    int loaded_cjk = (c->face_count > 0) ? 1 : 0;
    for (int i = 0; !loaded_cjk && kCjkPaths[i] != NULL; ++i) {
        if (acv_cjk_load_blob_locked(c, kCjkPaths[i])) {
            loaded_cjk = 1;
        }
    }

    /* 3. Shell-free fc-match lookup if on NixOS/Flatpak/custom font path. */
    if (!loaded_cjk) {
        char fc_path[512];
        if (acv_cjk_query_fcmatch(fc_path, sizeof(fc_path))) {
            (void)acv_cjk_load_blob_locked(c, fc_path);
        }
    }

    /* 4. Extended-Unicode Latin/Cyrillic/Greek/Symbol fallback face. */
    static const char* const kUnicodeFallbacks[] = {
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        NULL
    };
    for (int i = 0; c->blob_count < ACV_CJK_MAX_BLOBS && c->face_count < ACV_CJK_MAX_FACES &&
                    kUnicodeFallbacks[i] != NULL; ++i) {
        if (acv_cjk_load_blob_locked(c, kUnicodeFallbacks[i])) {
            break;
        }
    }

    c->ready = (c->face_count > 0) ? 1 : 0;
#endif
    if (!c->ready && c->backend_desc[0] == '\0') {
        snprintf(c->backend_desc, sizeof(c->backend_desc), "none");
    }
}

#ifdef _WIN32
static BOOL CALLBACK acv_cjk_win_once_cb(PINIT_ONCE once, PVOID param, PVOID* ctx)
{
    (void)once; (void)param; (void)ctx;
    acv_cjk_do_init();
    return TRUE;
}
#endif

static void acv_cjk_ensure_init(void)
{
#ifdef _WIN32
    InitOnceExecuteOnce(&s_acv_cjk_once, acv_cjk_win_once_cb, NULL, NULL);
#else
    pthread_once(&s_acv_cjk_once, acv_cjk_do_init);
#endif
}

static uint32_t acv_cjk_hash_cp(uint32_t cp)
{
    return (cp * 2654435761u) & (ACV_CJK_HASH_SIZE - 1u);
}

static void acv_cjk_hash_remove(AcvCjkCache* c, uint32_t cp, int slot)
{
    uint32_t idx = acv_cjk_hash_cp(cp);
    for (int step = 0; step < ACV_CJK_HASH_SIZE; ++step) {
        int s = c->hash_slot[idx];
        if (s == -1) return;
        if (s == slot) {
            c->hash_slot[idx] = -1;
            uint32_t next = (idx + 1u) & (ACV_CJK_HASH_SIZE - 1u);
            while (c->hash_slot[next] != -1) {
                int ns = c->hash_slot[next];
                c->hash_slot[next] = -1;
                uint32_t ridx = acv_cjk_hash_cp(c->slot_cp[ns]);
                while (c->hash_slot[ridx] != -1) ridx = (ridx + 1u) & (ACV_CJK_HASH_SIZE - 1u);
                c->hash_slot[ridx] = ns;
                next = (next + 1u) & (ACV_CJK_HASH_SIZE - 1u);
            }
            return;
        }
        idx = (idx + 1u) & (ACV_CJK_HASH_SIZE - 1u);
    }
}

static int acv_cjk_rasterize_stb_locked(AcvCjkCache* c, uint32_t cp, int slot, AcvCjkGlyph* out_gl)
{
    for (int fi = 0; fi < c->face_count; ++fi) {
        const AcvStbFace* face = &c->faces[fi];
        const int gidx = stbtt_FindGlyphIndex(&face->info, (int)cp);
        if (gidx == 0) continue;

        int adv_raw = 0, lsb_raw = 0;
        stbtt_GetGlyphHMetrics(&face->info, gidx, &adv_raw, &lsb_raw);
        int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
        stbtt_GetGlyphBitmapBox(&face->info, gidx, face->scale, face->scale, &ix0, &iy0, &ix1, &iy1);

        uint8_t cell_gray[ACV_CJK_CELL * ACV_CJK_CELL];
        memset(cell_gray, 0, sizeof(cell_gray));

        const int gw = ix1 - ix0;
        const int gh = iy1 - iy0;
        const int draw_x = 2;
        if (gw > 0 && gh > 0) {
            /* Position baseline so typical CJK em-box sits centered in the 32x32 cell. */
            const float asc_px  = (float)face->ascent * face->scale;
            const float desc_px = (float)face->descent * face->scale; /* negative */
            const float em_h    = asc_px - desc_px;
            int baseline_y = (int)floorf(((float)ACV_CJK_CELL - em_h) * 0.5f + asc_px + 0.5f);
            if (baseline_y < 20) baseline_y = 20;
            if (baseline_y > 27) baseline_y = 27;

            int dst_x = draw_x + (ix0 > 0 ? ix0 : 0);
            int dst_y = baseline_y + iy0;
            if (dst_x + gw > ACV_CJK_CELL - 1) dst_x = (ACV_CJK_CELL - 1) - gw;
            if (dst_x < 1) dst_x = 1;
            if (dst_y + gh > ACV_CJK_CELL - 1) dst_y = (ACV_CJK_CELL - 1) - gh;
            if (dst_y < 1) dst_y = 1;

            const int max_w = ACV_CJK_CELL - dst_x;
            const int max_h = ACV_CJK_CELL - dst_y;
            if (max_w > 0 && max_h > 0) {
                stbtt_MakeGlyphBitmap(&face->info,
                                      cell_gray + dst_y * ACV_CJK_CELL + dst_x,
                                      gw < max_w ? gw : max_w,
                                      gh < max_h ? gh : max_h,
                                      ACV_CJK_CELL,
                                      face->scale, face->scale,
                                      gidx);
            }
        }

        const int gx = (slot % ACV_CJK_COLS) * ACV_CJK_CELL;
        const int gy = (slot / ACV_CJK_COLS) * ACV_CJK_CELL;
        for (int cy = 0; cy < ACV_CJK_CELL; ++cy) {
            uint32_t* dst = c->atlas_rgba + (size_t)(gy + cy) * ACV_CJK_TEX_W + gx;
            const uint8_t* src = cell_gray + (size_t)cy * ACV_CJK_CELL;
            for (int cx = 0; cx < ACV_CJK_CELL; ++cx) {
                const uint8_t a = c->alpha_lut[src[cx]];
                dst[cx] = ((uint32_t)a << 24) | 0x00FFFFFFu;
            }
        }

        const float kScale = 15.4f / (float)ACV_CJK_FONT_PX;
        float adv_px = ((float)adv_raw * face->scale);
        if (adv_px < 1.0f) adv_px = (float)ACV_CJK_FONT_PX * 0.5f;
        float adv16 = adv_px * kScale;
        if (adv16 < 3.5f) adv16 = 3.5f;

        out_gl->cp       = cp;
        out_gl->slot     = (uint16_t)slot;
        out_gl->adv16    = adv16;
        out_gl->xoff16   = (float)draw_x * kScale;
        out_gl->draw_w16 = (float)ACV_CJK_CELL * kScale;
        out_gl->draw_h16 = (float)ACV_CJK_CELL * kScale;
        return 1;
    }
    return 0;
}

#ifdef _WIN32
static int acv_cjk_rasterize_gdi_locked(AcvCjkCache* c, uint32_t cp, int slot, AcvCjkGlyph* out_gl)
{
    if (!c->gdi_ready || !c->hdc || !c->dib_bits) return 0;
    wchar_t wbuf[2];
    int wlen = 0;
    if (cp <= 0xFFFFu) {
        wbuf[0] = (wchar_t)cp;
        wlen = 1;
    } else if (cp <= 0x10FFFFu) {
        uint32_t v = cp - 0x10000u;
        wbuf[0] = (wchar_t)(0xD800u + (v >> 10));
        wbuf[1] = (wchar_t)(0xDC00u + (v & 0x3FFu));
        wlen = 2;
    } else {
        return 0;
    }

    SelectObject(c->hdc, c->font_primary);
    if (wlen == 1) {
        WORD gi = 0;
        if (GetGlyphIndicesW(c->hdc, wbuf, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) == 1 && gi == 0xFFFFu) {
            if (!c->font_fallback) return 0;
            SelectObject(c->hdc, c->font_fallback);
            if (GetGlyphIndicesW(c->hdc, wbuf, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) == 1 && gi == 0xFFFFu) {
                SelectObject(c->hdc, c->font_primary);
                return 0;
            }
        }
    }

    memset(c->dib_bits, 0, (size_t)ACV_CJK_CELL * (size_t)ACV_CJK_CELL * sizeof(uint32_t));
    SIZE sz = { 0, 0 };
    GetTextExtentPoint32W(c->hdc, wbuf, wlen, &sz);

    int draw_y = (ACV_CJK_CELL - sz.cy) / 2;
    if (draw_y < 0) draw_y = 0;
    const int draw_x = 2;
    RECT rc = { 0, 0, ACV_CJK_CELL, ACV_CJK_CELL };
    ExtTextOutW(c->hdc, draw_x, draw_y, ETO_CLIPPED, &rc, wbuf, (UINT)wlen, NULL);
    GdiFlush();
    SelectObject(c->hdc, c->font_primary);

    const int gx = (slot % ACV_CJK_COLS) * ACV_CJK_CELL;
    const int gy = (slot / ACV_CJK_COLS) * ACV_CJK_CELL;
    for (int cy = 0; cy < ACV_CJK_CELL; ++cy) {
        uint32_t* dst = c->atlas_rgba + (size_t)(gy + cy) * ACV_CJK_TEX_W + gx;
        const uint32_t* src = c->dib_bits + (size_t)cy * ACV_CJK_CELL;
        for (int cx = 0; cx < ACV_CJK_CELL; ++cx) {
            const uint32_t px = src[cx];
            const unsigned r = (px >> 16) & 0xFFu;
            const unsigned g = (px >> 8) & 0xFFu;
            const unsigned b = px & 0xFFu;
            unsigned m = r;
            if (g > m) m = g;
            if (b > m) m = b;
            const uint8_t a = c->alpha_lut[m];
            dst[cx] = ((uint32_t)a << 24) | 0x00FFFFFFu;
        }
    }

    const float kScale = 15.4f / (float)ACV_CJK_FONT_PX;
    float adv = (sz.cx > 0 ? (float)sz.cx : (float)ACV_CJK_FONT_PX) * kScale;
    if (adv < 3.5f) adv = 3.5f;

    out_gl->cp       = cp;
    out_gl->slot     = (uint16_t)slot;
    out_gl->adv16    = adv;
    out_gl->xoff16   = (float)draw_x * kScale;
    out_gl->draw_w16 = (float)ACV_CJK_CELL * kScale;
    out_gl->draw_h16 = (float)ACV_CJK_CELL * kScale;
    return 1;
}
#endif

int acv_cjk_get_glyph(uint32_t cp, AcvCjkGlyph* out_glyph)
{
    if (cp < 0x80u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
    acv_cjk_ensure_init();
    AcvCjkCache* c = &g_acv_cjk;
    if (!c->ready || !c->atlas_rgba) return 0;

    acv_cjk_lock();
    uint32_t h = acv_cjk_hash_cp(cp);
    for (int probe = 0; probe < ACV_CJK_HASH_SIZE; ++probe) {
        const int s = c->hash_slot[h];
        if (s == -1) break;
        if (c->slot_cp[s] == cp) {
            const AcvCjkGlyph cached = c->slot_glyph[s];
            acv_cjk_unlock();
            if (cached.slot == 0u) return 0; /* Negative-cached missing codepoint */
            if (out_glyph) *out_glyph = cached;
            return 1;
        }
        h = (h + 1u) & (ACV_CJK_HASH_SIZE - 1u);
    }

    const int slot = c->next_slot;
    c->next_slot = (c->next_slot + 1 >= ACV_CJK_MAX_SLOTS) ? 1 : (c->next_slot + 1);
    if (c->slot_cp[slot] != 0u) {
        acv_cjk_hash_remove(c, c->slot_cp[slot], slot);
        c->slot_cp[slot] = 0u;
    }

    AcvCjkGlyph gl;
    memset(&gl, 0, sizeof(gl));
    int ok = acv_cjk_rasterize_stb_locked(c, cp, slot, &gl);
#ifdef _WIN32
    if (!ok) {
        ok = acv_cjk_rasterize_gdi_locked(c, cp, slot, &gl);
    }
#endif
    if (!ok) {
        /* Negative-cache missing glyph with slot=0 so unmapped codepoints don't re-probe per frame. */
        gl.cp   = cp;
        gl.slot = 0u;
    }

    c->slot_cp[slot]    = cp;
    c->slot_glyph[slot] = gl;
    h = acv_cjk_hash_cp(cp);
    while (c->hash_slot[h] != -1) h = (h + 1u) & (ACV_CJK_HASH_SIZE - 1u);
    c->hash_slot[h] = slot;

    if (ok) {
        c->ver++;
        c->row_ver[slot / ACV_CJK_COLS] = c->ver;
        if (out_glyph) *out_glyph = gl;
    }
    acv_cjk_unlock();
    return ok;
}

float acv_cjk_codepoint_advance(uint32_t cp, float scale)
{
    if (scale <= 0.0f) return 0.0f;
    if (cp < 0x80u) {
        const int idx = (cp >= 32u && cp < 127u) ? (int)(cp - 32u) : (int)('?' - 32);
        return ((float)s_acv_ascii_adv16[idx] / 16.0f) * scale;
    }
    AcvCjkGlyph gl;
    if (acv_cjk_get_glyph(cp, &gl)) {
        return gl.adv16 * scale;
    }
    return ((float)s_acv_ascii_adv16['?' - 32] / 16.0f) * scale;
}

float acv_cjk_measure_utf8(const char* text, float scale)
{
    if (!text || scale <= 0.0f) return 0.0f;
    float w = 0.0f;
    const char* p = text;
    while (*p) {
        const uint32_t cp = acv_utf8_next(&p);
        w += acv_cjk_codepoint_advance(cp, scale);
    }
    return w;
}

uint32_t acv_cjk_version(void)
{
    acv_cjk_ensure_init();
    AcvCjkCache* c = &g_acv_cjk;
    if (!c->ready) return 0u;
    acv_cjk_lock();
    const uint32_t v = c->ver;
    acv_cjk_unlock();
    return v;
}

uint32_t acv_cjk_row_version(int row)
{
    if (row < 0 || row >= ACV_CJK_ROWS) return 0u;
    acv_cjk_ensure_init();
    AcvCjkCache* c = &g_acv_cjk;
    if (!c->ready) return 0u;
    acv_cjk_lock();
    const uint32_t v = c->row_ver[row];
    acv_cjk_unlock();
    return v;
}

const uint8_t* acv_cjk_pixels(void)
{
    acv_cjk_ensure_init();
    return g_acv_cjk.ready ? (const uint8_t*)g_acv_cjk.atlas_rgba : NULL;
}

void acv_cjk_set_locale_hint(const char* locale_tag)
{
    if (!locale_tag || !*locale_tag) return;
    acv_cjk_ensure_init();
    AcvCjkCache* c = &g_acv_cjk;
    acv_cjk_lock();
    if (strncmp(c->locale_hint, locale_tag, sizeof(c->locale_hint) - 1u) != 0) {
        snprintf(c->locale_hint, sizeof(c->locale_hint), "%s", locale_tag);
        if (c->blob_count > 0) {
            c->face_count = 0;
            for (int bi = 0; bi < c->blob_count; ++bi) {
                (void)acv_cjk_register_blob_faces_locked(c, bi);
            }
            if (c->face_count > 0) {
                snprintf(c->backend_desc, sizeof(c->backend_desc),
                         "stb_truetype:%s[%d]", c->blobs[0].path, c->faces[0].subfont_idx);
            }
            acv_cjk_reset_glyphs_locked(c);
        }
    }
    acv_cjk_unlock();
}

int acv_cjk_load_font_file(const char* path)
{
    if (!path || !*path) return 0;
    acv_cjk_ensure_init();
    AcvCjkCache* c = &g_acv_cjk;
    if (!c->atlas_rgba) return 0;
    acv_cjk_lock();
    /* Prepend as highest-priority face when explicitly requested. */
    AcvFontBlob saved_blobs[ACV_CJK_MAX_BLOBS];
    int saved_n = c->blob_count;
    char saved_desc[sizeof(c->backend_desc)];
    memcpy(saved_blobs, c->blobs, sizeof(saved_blobs));
    memcpy(saved_desc, c->backend_desc, sizeof(saved_desc));

    c->blob_count = 0;
    c->face_count = 0;
    c->backend_desc[0] = '\0';
    int ok = acv_cjk_load_blob_locked(c, path);
    for (int i = 0; i < saved_n && c->blob_count < ACV_CJK_MAX_BLOBS; ++i) {
        if (strcmp(saved_blobs[i].path, path) == 0) {
#ifndef _WIN32
            if (saved_blobs[i].is_mmap) munmap((void*)saved_blobs[i].data, saved_blobs[i].size);
#else
            free((void*)saved_blobs[i].data);
#endif
            continue;
        }
        const int idx = c->blob_count;
        c->blobs[c->blob_count++] = saved_blobs[i];
        (void)acv_cjk_register_blob_faces_locked(c, idx);
    }
    if (!ok && c->backend_desc[0] == '\0') {
        memcpy(c->backend_desc, saved_desc, sizeof(saved_desc));
    }
    if (ok) {
        c->ready = 1;
        acv_cjk_reset_glyphs_locked(c);
    } else if (c->face_count > 0
#ifdef _WIN32
               || c->gdi_ready
#endif
               ) {
        c->ready = 1;
    }
    acv_cjk_unlock();
    return ok;
}

const char* acv_cjk_backend_info(void)
{
    acv_cjk_ensure_init();
    return g_acv_cjk.backend_desc;
}

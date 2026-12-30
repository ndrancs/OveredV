/*
 * OveredV Cross-Platform Dynamic Unicode / CJK Font Atlas & UTF-8 Layout Tests (#47)
 */

#include "acv_cjk_font.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static bool is_valid_utf8_no_replacement(const std::string& s)
{
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end) {
        const uint32_t cp = acv_utf8_next_n(&p, end);
        if (cp == 0u || cp == 0xFFFDu) return false;
    }
    return true;
}

static uint32_t first_codepoint(const std::string& s)
{
    const char* p = s.data();
    const char* end = p + s.size();
    return acv_utf8_next_n(&p, end);
}

static uint32_t last_codepoint(const std::string& s)
{
    const char* p = s.data();
    const char* end = p + s.size();
    uint32_t last = 0u;
    while (p < end) {
        last = acv_utf8_next_n(&p, end);
    }
    return last;
}

static unsigned count_nonzero_alpha_in_cell(int slot)
{
    const uint8_t* rgba = acv_cjk_pixels();
    assert(rgba != nullptr);
    const int gx = (slot % ACV_CJK_COLS) * ACV_CJK_CELL;
    const int gy = (slot / ACV_CJK_COLS) * ACV_CJK_CELL;
    unsigned lit = 0u;
    for (int y = 0; y < ACV_CJK_CELL; ++y) {
        for (int x = 0; x < ACV_CJK_CELL; ++x) {
            const size_t off = ((size_t)(gy + y) * ACV_CJK_TEX_W + (size_t)(gx + x)) * 4u;
            const uint8_t r = rgba[off + 0];
            const uint8_t g = rgba[off + 1];
            const uint8_t b = rgba[off + 2];
            const uint8_t a = rgba[off + 3];
            if (a > 0u) {
                assert(r == 255u && g == 255u && b == 255u);
                ++lit;
            }
        }
    }
    return lit;
}

static void test_utf8_decoder()
{
    // Valid 1-, 2-, 3-, and 4-byte UTF-8 sequences: "Aé装𠀀"
    const char* sample = "A\xC3\xA9\xE8\xA3\x85\xF0\xA0\x80\x80";
    const char* p = sample;
    assert(acv_utf8_next(&p) == (uint32_t)'A');
    assert(acv_utf8_next(&p) == 0x00E9u);
    assert(acv_utf8_next(&p) == 0x88C5u);
    assert(acv_utf8_next(&p) == 0x20000u);
    assert(acv_utf8_next(&p) == 0u);

    // Overlong 2-byte ('/' = 0xC0 0xAF), UTF-16 surrogate (0xED 0xA0 0x80), and trailing ASCII 'Z'
    const char bad[] = "\xC0\xAF\xED\xA0\x80Z";
    const char* bp = bad;
    std::vector<uint32_t> cps;
    while (*bp) cps.push_back(acv_utf8_next(&bp));
    assert(!cps.empty());
    assert(cps.front() == 0xFFFDu);
    assert(cps.back() == (uint32_t)'Z');

    // Truncated 3-byte sequence at bounded slice end
    const char trunc_buf[] = "\xE8\xA3\x85";
    const char* tp = trunc_buf;
    assert(acv_utf8_next_n(&tp, trunc_buf + 2) == 0xFFFDu);
}

static void test_utf8_truncation_clipping_and_kinsoku_wrap()
{
    // Byte-budget truncation never splits multi-byte codepoints ("装甲核心V" = 3+3+3+3+1 bytes)
    const std::string title = "\xE8\xA3\x85\xE7\x94\xB2\xE6\xA0\xB8\xE5\xBF\x83V";
    assert(acv::utf8_truncate_bytes(title, 6) == "\xE8\xA3\x85\xE7\x94\xB2");
    assert(acv::utf8_truncate_bytes(title, 7) == "\xE8\xA3\x85\xE7\x94\xB2");
    assert(acv::utf8_truncate_bytes(title, 8) == "\xE8\xA3\x85\xE7\x94\xB2");
    assert(acv::utf8_truncate_bytes(title, 9) == "\xE8\xA3\x85\xE7\x94\xB2\xE6\xA0\xB8");
    assert(is_valid_utf8_no_replacement(acv::utf8_truncate_bytes(title, 7)));

    // Deterministic synthetic width model (ASCII = 8px, CJK = 14px) to test layout geometry
    auto synth_measure = [](const char* s, float sc) -> float {
        float w = 0.0f;
        const char* p = s;
        while (*p) {
            const uint32_t cp = acv_utf8_next(&p);
            w += ((cp < 0x80u) ? 8.0f : 14.0f) * sc;
        }
        return w;
    };

    const std::string mixed = "OVEREDV \xE8\xA3\x85\xE7\x94\xB2\xE6\xA0\xB8\xE5\xBF\x83\xEF\xBC\x9A\xE5\xAE\xA1\xE5\x88\xA4\xE6\x97\xA5 (BLUS31194)";
    for (float budget : { 48.0f, 75.0f, 96.0f, 125.0f, 160.0f }) {
        const std::string clipped = acv::utf8_clip_ellipsis(mixed, 1.0f, budget, synth_measure);
        assert(is_valid_utf8_no_replacement(clipped));
        assert(synth_measure(clipped.c_str(), 1.0f) <= budget + 0.5f);

        const std::string tail = acv::utf8_tail_fit_ellipsis(mixed + "_", 1.0f, budget, synth_measure);
        assert(is_valid_utf8_no_replacement(tail));
        assert(synth_measure(tail.c_str(), 1.0f) <= budget + 0.5f);
        assert(!tail.empty() && tail.back() == '_');
    }

    // Kinsoku wrapping: ensure closing punctuation (， 。 ！ ）) never begins a wrapped line
    // and opening brackets (【 （) never sit orphaned at the end of a wrapped line.
    const std::string para =
        "在 OVERED 服务器上，本地【Mod 覆盖】已自动禁用。请切换至离线（OFFLINE）或局域网模式！\n第二段：正常显示。";
    for (float wrap_w : { 112.0f, 126.0f, 140.0f, 168.0f }) {
        const auto lines = acv::utf8_wrap_lines(para, 1.0f, wrap_w, synth_measure);
        assert(lines.size() >= 3u);
        for (const auto& ln : lines) {
            assert(is_valid_utf8_no_replacement(ln));
            assert(synth_measure(ln.c_str(), 1.0f) <= wrap_w + 0.5f);
            if (!ln.empty()) {
                assert(!acv_is_cjk_no_line_start(first_codepoint(ln)));
                assert(!acv_is_cjk_no_line_end(last_codepoint(ln)));
            }
        }
    }
}

static void test_corrupt_font_rejection_and_live_glyph_atlas()
{
    // Bounds validator must reject truncated/garbage font files cleanly without crashing.
    const fs::path bad_ttf = fs::temp_directory_path() / "overedv_corrupt_test_47.ttf";
    {
        std::ofstream out(bad_ttf, std::ios::binary);
        const char bogus[128] = { 0x00, 0x01, 0x00, 0x00, 0x00, 0x20, 'c', 'm', 'a', 'p', 0x7F, 0x7F, 0x7F, 0x7F };
        out.write(bogus, sizeof(bogus));
    }
    assert(acv_cjk_load_font_file(bad_ttf.string().c_str()) == 0);
    std::error_code ec;
    fs::remove(bad_ttf, ec);

    std::printf("Active CJK font backend: %s\n", acv_cjk_backend_info());
    assert(std::strlen(acv_cjk_backend_info()) > 4u);
    assert(std::strcmp(acv_cjk_backend_info(), "none") != 0);

    // Rasterize Simplified Chinese ('装' U+88C5, '甲' U+7532, '核' U+6838, '心' U+5FC3)
    // and extended Latin ('é' U+00E9) on demand into the 2048x1024 RGBA8 atlas.
    const uint32_t test_cps[] = { 0x88C5u, 0x7532u, 0x6838u, 0x5FC3u, 0x00E9u };
    for (uint32_t cp : test_cps) {
        const uint32_t prev_ver = acv_cjk_version();
        AcvCjkGlyph gl{};
        const int ok = acv_cjk_get_glyph(cp, &gl);
        assert(ok == 1);
        assert(gl.cp == cp);
        assert(gl.slot >= 1u && gl.slot < ACV_CJK_MAX_SLOTS);
        assert(gl.adv16 >= 3.5f && gl.adv16 <= 24.0f);
        assert(count_nonzero_alpha_in_cell(gl.slot) >= 12u);

        const uint32_t new_ver = acv_cjk_version();
        assert(new_ver > prev_ver);
        assert(acv_cjk_row_version(gl.slot / ACV_CJK_COLS) == new_ver);

        // Repeat lookup must hit O(1) cache without bumping atlas version or re-rasterizing!
        AcvCjkGlyph cached{};
        assert(acv_cjk_get_glyph(cp, &cached) == 1);
        assert(cached.slot == gl.slot);
        assert(std::fabs(cached.adv16 - gl.adv16) < 1e-4f);
        assert(acv_cjk_version() == new_ver);
    }

    // Full UTF-8 string width measurement matches sum of per-codepoint advances.
    const char* s = "ACV \xE8\xA3\x85\xE7\x94\xB2\xE6\xA0\xB8\xE5\xBF\x83";
    const float w1 = acv_cjk_measure_utf8(s, 1.0f);
    const float w2 = acv_cjk_measure_utf8("ACV ", 1.0f) +
                     acv_cjk_measure_utf8("\xE8\xA3\x85\xE7\x94\xB2\xE6\xA0\xB8\xE5\xBF\x83", 1.0f);
    assert(w1 > 40.0f && std::fabs(w1 - w2) < 1e-3f);
}

int main()
{
    std::printf("Running Cross-Platform Dynamic CJK Font Atlas & UTF-8 Layout tests (#47)...\n");
    test_utf8_decoder();
    test_utf8_truncation_clipping_and_kinsoku_wrap();
    test_corrupt_font_rejection_and_live_glyph_atlas();
    std::printf("ALL UTF-8 LAYOUT & CJK FONT ATLAS TESTS PASSED!\n");
    return 0;
}

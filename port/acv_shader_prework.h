#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace acv {

struct ShaderPreworkParams {
    bool        is_acvd    = false; // false = BLUS30516-01.03 (ACV), true = BLUS31194-01.01 (ACVD)
    std::string vfs_root;           // Parent directory containing PS3_GAME/
    std::string hdd0_root;          // Host /dev_hdd0 root (for game/<TITLE_ID>/USRDIR/bind/patch.bnd)
    std::string eboot_path;         // Path to decrypted EBOOT.elf / EBOOT.BIN
    bool        force      = false; // Ignore precompile.stamp / pso_index.built (Rebuild Shader Cache)
};

enum class ShaderPreworkResult : int {
    Off = 0,
    NoArchives,
    UpToDate,
    Done,
    Skipped,
    Failed,
};

struct ShaderPreworkSummary {
    ShaderPreworkResult result        = ShaderPreworkResult::Off;
    unsigned            programs      = 0;
    unsigned            shaders       = 0;
    unsigned            built         = 0;
    unsigned            cached        = 0;
    unsigned            failed        = 0;
    unsigned            index_rows    = 0;
    unsigned            index_found   = 0;
    int                 threads       = 0;
    double              seconds       = 0.0;
};

struct ExtractedCgShader {
    std::string          label;
    std::vector<uint8_t> cg_bytes;
    bool                 is_2d = false;
};

/* Pure FromSoftware BND3 / .vpo / .fpo / EBOOT CgBinaryProgram extractors (unit-tested standalone). */
bool unwrap_fromsoft_cg_shader(const uint8_t* data, size_t len,
                               const uint8_t** out_cg, size_t* out_len);
int  extract_shaders_from_bnd3(const uint8_t* data, size_t len,
                               const std::string& archive_label, bool default_2d,
                               std::vector<ExtractedCgShader>* out, int depth = 0);
int  extract_shaders_from_elf(const uint8_t* data, size_t len,
                              std::vector<ExtractedCgShader>* out);

/* Fast check: returns true when a precompile / pipeline-index pass has work to do. */
bool shader_prework_needed(const ShaderPreworkParams& params);

/* Run the startup or rebuild shader precompile pass synchronously on the calling
 * thread while worker threads compile HLSL -> DXBC and queue pipeline-index rows.
 * Optional `poll_cb` runs every ~60 ms so the UI overlay can repaint its progress bar. */
ShaderPreworkSummary shader_prework_run(const ShaderPreworkParams& params,
                                        void (*poll_cb)(void) = nullptr);

/* Thread-safe live progress query for the OveredV Hub / Overlay UI.
 * Returns true while reading archives or compiling shaders. */
bool shader_prework_status(float* out_fraction, char* out_text, int text_cap,
                           unsigned* out_done = nullptr, unsigned* out_total = nullptr);

/* Request early cancellation (remaining shaders compile on-demand as before). */
void shader_prework_skip();

/* Canonical pipeline-index game tag ("BLUS30516-01.03" or "BLUS31194-01.01"). */
const char* shader_prework_game_tag(bool is_acvd);

} // namespace acv

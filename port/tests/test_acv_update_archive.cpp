#include "acv_update_archive.h"
#include <cassert>
#include <filesystem>
#include <iostream>

namespace
{
using Bytes = std::vector<uint8_t>;
void u16(Bytes &b, uint32_t v)
{
    b.push_back(static_cast<uint8_t>(v & 255));
    b.push_back(static_cast<uint8_t>((v >> 8) & 255));
}
void u32(Bytes &b, uint32_t v)
{
    u16(b, v & 65535);
    u16(b, v >> 16);
}
Bytes archive(const std::string &name = "OveredV.exe", const std::string &local_name = "OveredV.exe",
              uint32_t attrs = 0100644u << 16, const Bytes &extra = {})
{
    Bytes b;
    u32(b, 0x04034b50);
    u16(b, 20);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0);
    u16(b, static_cast<uint32_t>(local_name.size()));
    u16(b, 0);
    b.insert(b.end(), local_name.begin(), local_name.end());
    const uint32_t offset = static_cast<uint32_t>(b.size());
    u32(b, 0x02014b50);
    u16(b, 0x314);
    u16(b, 20);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u32(b, 0);
    u32(b, 0);
    u32(b, 0);
    u16(b, static_cast<uint32_t>(name.size()));
    u16(b, static_cast<uint32_t>(extra.size()));
    u16(b, 0);
    u16(b, 0);
    u16(b, 0);
    u32(b, attrs);
    u32(b, 0);
    b.insert(b.end(), name.begin(), name.end());
    b.insert(b.end(), extra.begin(), extra.end());
    const uint32_t central_size = static_cast<uint32_t>(b.size()) - offset;
    u32(b, 0x06054b50);
    u16(b, 0);
    u16(b, 0);
    u16(b, 1);
    u16(b, 1);
    u32(b, central_size);
    u32(b, offset);
    u16(b, 0);
    return b;
}
} // namespace
int main()
{
    const auto root = std::filesystem::temp_directory_path() / "acv-update-archive-tests";
    std::filesystem::create_directories(root);
    const auto file = root / "test.zip";
    auto check = [&](const Bytes &bytes, bool accepted)
    {
        std::ofstream out(file, std::ios::binary);
        out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.close();
        assert(acv::update_archive_preflight(file.string()) == accepted);
    };
    const Bytes valid = archive();
    check(valid, true);
    for (size_t n = 0; n < valid.size(); ++n)
        check(Bytes(valid.begin(), valid.begin() + n), false);
    check(archive("OveredV.exe", "../evil.exe"), false);
    check(archive("../evil.exe", "../evil.exe"), false);
    check(archive("OveredV.exe", "OveredV.exe", 0120777u << 16), false);        // symlink
    check(archive("OveredV.exe", "OveredV.exe", 0060600u << 16), false);        // block device
    check(archive("OveredV.exe", "OveredV.exe", 0x400), false);                 // Windows reparse
    check(archive("OveredV.exe", "OveredV.exe", 0, {0x75, 0x70, 0, 0}), false); // Unicode path override
    check(archive("OveredV.exe", "OveredV.exe", 0, {1, 0, 0, 0}), false);       // ZIP64
    auto multi = valid;
    multi[multi.size() - 18] = 1;
    check(multi, false);
    auto trailing = valid;
    trailing.push_back(0);
    check(trailing, false);
    check(archive("SDL2.dll", "SDL2.dll"), false); // incomplete release
    for (const char *path : {"bin/a//", "bin/../a", "bin/a:stream", "bin/NUL.txt", "port/gamedata/a",
                             "licenses/portable.txt", "bin/overedv_game.dll", "bin/overedvd_game.dll",
                             "bin/overedvd_game.so", "acvd/overedvd_game.dll", "world_backups/slot1.zip",
                             "port/world_backups/a", "bin/build_manifest.json"})
        assert(!acv::update_archive_path_allowed(path));
    assert(acv::update_archive_path_allowed("port/titles/acvd/acvd_game_calls.h"));
    assert(!acv::update_archive_path_allowed(std::string("bin/a\0b", 7)));

    // Verify self-contained STORED + fixed-Huffman DEFLATE extraction & CRC-32 validation.
    {
        auto make_entry = [](Bytes &out_local, Bytes &out_cd, const std::string &name,
                             uint16_t method, uint32_t crc, const Bytes &comp_payload, uint32_t uncomp_len) {
            const uint32_t local_off = static_cast<uint32_t>(out_local.size());
            u32(out_local, 0x04034b50u);
            u16(out_local, 20);
            u16(out_local, 0);
            u16(out_local, method);
            u16(out_local, 0);
            u16(out_local, 0);
            u32(out_local, crc);
            u32(out_local, static_cast<uint32_t>(comp_payload.size()));
            u32(out_local, uncomp_len);
            u16(out_local, static_cast<uint32_t>(name.size()));
            u16(out_local, 0);
            out_local.insert(out_local.end(), name.begin(), name.end());
            out_local.insert(out_local.end(), comp_payload.begin(), comp_payload.end());

            u32(out_cd, 0x02014b50u);
            u16(out_cd, 0x0314u);
            u16(out_cd, 20);
            u16(out_cd, 0);
            u16(out_cd, method);
            u16(out_cd, 0);
            u16(out_cd, 0);
            u32(out_cd, crc);
            u32(out_cd, static_cast<uint32_t>(comp_payload.size()));
            u32(out_cd, uncomp_len);
            u16(out_cd, static_cast<uint32_t>(name.size()));
            u16(out_cd, 0);
            u16(out_cd, 0);
            u16(out_cd, 0);
            u16(out_cd, 0);
            u32(out_cd, 0100644u << 16);
            u32(out_cd, local_off);
            out_cd.insert(out_cd.end(), name.begin(), name.end());
        };
        const std::string exe_txt = "MZ-OveredV-v0.9.12";
        const Bytes exe_raw(exe_txt.begin(), exe_txt.end());
        const uint32_t exe_crc = acv::detail_zip::crc32_ieee(exe_raw.data(), exe_raw.size());

        // DEFLATE uncompressed block (BFINAL=1, BTYPE=00) carrying "SDL2-DLL-PAYLOAD"
        const std::string dll_txt = "SDL2-DLL-PAYLOAD";
        const uint16_t dlen = static_cast<uint16_t>(dll_txt.size());
        const uint16_t dnlen = static_cast<uint16_t>(~dlen);
        Bytes deflate_b0 = {0x01u,
                            static_cast<uint8_t>(dlen & 0xFFu), static_cast<uint8_t>(dlen >> 8),
                            static_cast<uint8_t>(dnlen & 0xFFu), static_cast<uint8_t>(dnlen >> 8)};
        deflate_b0.insert(deflate_b0.end(), dll_txt.begin(), dll_txt.end());
        const uint32_t dll_crc = acv::detail_zip::crc32_ieee(
            reinterpret_cast<const uint8_t *>(dll_txt.data()), dll_txt.size());

        Bytes loc, cd;
        make_entry(loc, cd, "OveredV.exe", 0, exe_crc, exe_raw, static_cast<uint32_t>(exe_raw.size()));
        make_entry(loc, cd, "SDL2.dll", 8, dll_crc, deflate_b0, static_cast<uint32_t>(dll_txt.size()));
        const uint32_t cd_off = static_cast<uint32_t>(loc.size());
        loc.insert(loc.end(), cd.begin(), cd.end());
        u32(loc, 0x06054b50u);
        u16(loc, 0);
        u16(loc, 0);
        u16(loc, 2);
        u16(loc, 2);
        u32(loc, static_cast<uint32_t>(cd.size()));
        u32(loc, cd_off);
        u16(loc, 0);

        {
            std::ofstream out(file, std::ios::binary);
            out.write(reinterpret_cast<const char *>(loc.data()), static_cast<std::streamsize>(loc.size()));
        }
        const auto unpacked = root / "unpacked";
        std::string err;
        assert(acv::update_archive_extract_verified(file, unpacked, &err));
        {
            std::ifstream f_exe(unpacked / "OveredV.exe", std::ios::binary);
            std::string got_exe((std::istreambuf_iterator<char>(f_exe)), std::istreambuf_iterator<char>());
            assert(got_exe == exe_txt);
            std::ifstream f_dll(unpacked / "SDL2.dll", std::ios::binary);
            std::string got_dll((std::istreambuf_iterator<char>(f_dll)), std::istreambuf_iterator<char>());
            assert(got_dll == dll_txt);
        }

        // Corrupt 1 payload byte -> CRC-32 mismatch rejected!
        loc[30 + 11] ^= 0xFFu;
        {
            std::ofstream out(file, std::ios::binary);
            out.write(reinterpret_cast<const char *>(loc.data()), static_cast<std::streamsize>(loc.size()));
        }
        std::filesystem::remove_all(unpacked);
        assert(!acv::update_archive_extract_verified(file, unpacked, &err));
    }

    std::error_code rm_ec;
    std::filesystem::remove_all(root, rm_ec);
    std::cout << "PASS: test_acv_update_archive (truncation, paths, local/central mismatch, links, extras)\n";
}

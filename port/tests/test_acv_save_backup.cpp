#include "acv_save_backup.h"
#include "save_tools_test_support.h"
using namespace save_test;
int main() {
    Temp t;
    auto profile = t.root / "source", archive = t.root / "profile.zip", root = t.root / "profiles";
    fs::create_directories(root);
    auto g = valid_gprog();
    write(profile / "BLUS30516GAMEDAT0C8/GPROG.DAT", g);
    write(profile / "BLUS30516PAINT/PAINT.DAT", Bytes(0x1c618, 1));
    write(profile / "PARAM.SFO", "param");
    write(profile / "empty", Bytes{});
    write(profile / "ICON0.PNG", "image");
    write(profile / "world_backups/old/GPROG.DAT", "excluded");
    fs::remove_all(profile / "world_backups");
    for (const auto &path :
         {"world_backups.tmp/x", "old.bak/x", "x.tmp", "y.bak", "nested/acv_launcher.ini",
          "rpcn_account.ini", "credentials.json", "old.bak.123/x"})
        write(profile / path, "secret");
    std::string err;
    acv::BackupSummary summary;
    acv::BackupManifest manifest;
    assert(acv::export_save_profile_zip(profile, archive, {}, &summary, &err));
    assert(err.empty());
    assert(summary.file_count == 5 && summary.excluded_count == 8);
    assert(acv::inspect_save_backup_zip(archive, &manifest, &err));
    assert(manifest.schema_version == 1 && manifest.profile_name == "source" &&
           !manifest.is_world && manifest.files.size() == 5);
    // Independent standard CRC/SHA vectors, including padding boundary lengths.
    std::string abc = "abc", digits = "123456789";
    assert(crc32(Bytes(digits.begin(), digits.end())) == 0xcbf43926);
    assert(sha256(Bytes(abc.begin(), abc.end())) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(sha256(Bytes{}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert(sha256(Bytes(1000000, 'a')) ==
           "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    fs::path restored;
    assert(
        acv::import_save_backup_zip(archive, root, "restored", false, &restored, &manifest, &err));
    assert(read_file(restored / "BLUS30516GAMEDAT0C8/GPROG.DAT", g.size()) == g);
    assert(!acv::import_save_backup_zip(archive, root, "restored", false, nullptr, nullptr, &err));
    write(restored / "old-only", "retain me");
    assert(acv::import_save_backup_zip(archive, root, "restored", true, nullptr, nullptr, &err));
    bool backup = false;
    for (const auto &e : fs::directory_iterator(root))
        if (e.path().filename().string().starts_with("restored.bak.")) {
            backup = true;
            assert(read_file(e.path() / "old-only", 100) ==
                   Bytes({'r', 'e', 't', 'a', 'i', 'n', ' ', 'm', 'e'}));
        }
    assert(backup);
    assert(!fs::exists(restored / "old-only"));
    auto original = read_file(archive, 512ull * 1024 * 1024);
    auto entries = unzip_fixture(original);
    assert(entries.size() == 6);
    auto bad = t.root / "bad.zip";
    auto rejects = [&](const Bytes &bytes) {
        write(bad, bytes);
        assert(!acv::inspect_save_backup_zip(bad, nullptr, &err));
        assert(!err.empty());
        assert(!acv::import_save_backup_zip(bad, root, "bad", false, nullptr, nullptr, &err));
        assert(!fs::exists(root / "bad"));
    };
    auto corrupt = original;
    corrupt[30 + entries[0].name.size() + 10] ^= 1;
    rejects(corrupt); // CRC corruption.
    auto modified = entries;
    modified[1].data[0] ^= 1;
    rejects(zip(modified)); // Recomputed CRC, stale SHA.
    for (const std::string &name :
         {"savedata/../escape", "savedata/a/./b", "savedata/a//b", "savedata/a\\b", "/absolute",
          "C:/drive", "savedata/file:ads", "savedata/CON", "savedata/prn.txt", "savedata/AUX",
          "savedata/NUL", "savedata/COM1.bin", "savedata/lpt9", "savedata/trailing.",
          "savedata/trailing ", "savedata/", "savedata/\x7f"}) {
        auto es = entries;
        es[1].name = name;
        rejects(zip(es));
    }
    {
        auto es = entries;
        es[1].name = std::string("savedata/ab\0cd", 14);
        rejects(zip(es));
    }
    {
        auto es = entries;
        es[1].name = "savedata/" + std::string(240, 'x');
        rejects(zip(es));
    }
    {
        auto es = entries;
        es.push_back(es[1]);
        rejects(zip(es));
    }
    {
        auto es = entries;
        auto extra = es[1];
        extra.name = lower(extra.name);
        assert(extra.name != es[1].name);
        es.push_back(extra);
        rejects(zip(es));
    }
    for (uint32_t mode : {0120777u, 0020600u, 0104600u}) {
        auto es = entries;
        es[1].attr = mode << 16;
        rejects(zip(es));
    }
    {
        auto es = entries;
        es[1].attr |= 0x400;
        rejects(zip(es));
    }
    auto cd = le32(original.data() + original.size() - 6);
    {
        auto b = original;
        put32(b, cd + 42, 1);
        rejects(b);
    } // Misaligned local header.
    {
        auto b = original;
        b[8] = 8;
        rejects(b);
    } // Local method mismatch.
    {
        auto b = original;
        b[6] = 1;
        b[cd + 8] = 1;
        rejects(b);
    } // Encryption.
    {
        auto b = original;
        b[cd + 10] = 8;
        rejects(b);
    } // Deflate forbidden.
    {
        auto b = original;
        put32(b, cd + 24, 0xffffffff);
        rejects(b);
    } // ZIP64 sentinel/huge size.
    {
        auto b = original;
        put32(b, original.size() - 6, 0xfffffff0);
        rejects(b);
    } // Overflowed central offset.
    {
        auto b = original;
        size_t next = cd + 46 + entries[0].name.size();
        put32(b, next + 42, 0);
        rejects(b);
    } // Overlapping local ranges.
    for (size_t n = 0; n < original.size(); n += std::max<size_t>(1, original.size() / 41)) {
        auto b = original;
        b.resize(n);
        rejects(b);
    }
    {
        auto es = entries;
        std::string json(es[0].data.begin(), es[0].data.end());
        json.insert(1, "\"schema_version\":1,");
        es[0].data = Bytes(json.begin(), json.end());
        rejects(zip(es));
    }
    {
        auto es = entries;
        std::string json(es[0].data.begin(), es[0].data.end());
        auto pos = json.find("\"size\":");
        assert(pos != std::string::npos);
        json.insert(pos + 7, "18446744073709551616");
        es[0].data = Bytes(json.begin(), json.end());
        rejects(zip(es));
    }
    // Conservative Windows alias and file/directory-prefix rejection.
    for (const auto &name : {"savedata/CON .txt", "savedata/../x", "savedata/a"}) {
        auto es = entries;
        es[1].name = name;
        es.push_back({"savedata/a/child", {}});
        rejects(zip(es));
    }
    {
        auto es = entries;
        es.push_back({"savedata/Directory/one", {}});
        es.push_back({"savedata/directory/two", {}});
        rejects(zip(es));
    }
    {
        auto es = entries;
        for (size_t i = 0; i < 4096; ++i)
            es.push_back({"savedata/extra" + std::to_string(i), {}});
        rejects(zip(es));
    }
    {
        auto b = original;
        put32(b, cd + 20, 16u * 1024 * 1024 + 1);
        put32(b, cd + 24, 16u * 1024 * 1024 + 1);
        rejects(b);
    }
    assert(!acv::import_save_backup_zip(archive, root, ".acv-profile-operation.lock", true, nullptr,
                                        nullptr, &err));
    // Bad GPROG may be backed up and inspected, but never restored.
    write(profile / "BLUS30516GAMEDAT0C8/GPROG.DAT", "invalid");
    assert(acv::export_save_profile_zip(profile, bad, {}, nullptr, &err));
    assert(acv::inspect_save_backup_zip(bad, nullptr, &err));
    assert(!acv::import_save_backup_zip(bad, root, "bad-gprog", false, nullptr, nullptr, &err));
    write(profile / "BLUS30516GAMEDAT0C8/GPROG.DAT", g);
    // WORLD marker is preserved exactly and metadata cannot spoof it.
    const std::string marker = "world_synced=1\nworld_account=Raven\nworld_host=world.example\n";
    write(profile / "world_synced.marker", marker);
    auto world = t.root / "world.zip";
    assert(acv::export_save_profile_zip(profile, world, {}, nullptr, &err));
    assert(acv::inspect_save_backup_zip(world, &manifest, &err));
    assert(manifest.is_world && manifest.world_account == "Raven" &&
           manifest.world_host == "world.example");
    assert(acv::import_save_backup_zip(world, root, "world", false, nullptr, nullptr, &err));
    assert(read_file(root / "world/world_synced.marker", 4096) ==
           Bytes(marker.begin(), marker.end()));
    assert(!acv::import_save_backup_zip(archive, root, "world", true, nullptr, nullptr, &err));
    assert(acv::import_save_backup_zip(world, root, "world", true, nullptr, nullptr, &err));
    write(root / "world/world_synced.marker", "world_account=Other\nworld_host=world.example\n");
    assert(!acv::import_save_backup_zip(world, root, "world", true, nullptr, nullptr, &err));
    write(root / "world/world_synced.marker", "world_account=Raven\nworld_host=other.example\n");
    assert(!acv::import_save_backup_zip(world, root, "world", true, nullptr, nullptr, &err));
    {
        auto es = unzip_fixture(read_file(world, 512ull * 1024 * 1024));
        auto it = std::find_if(es.begin(), es.end(), [](const auto &e) {
            return e.name == "savedata/world_synced.marker";
        });
        assert(it != es.end());
        es.erase(it);
        rejects(zip(es));
    }
    fs::remove(profile / "world_synced.marker");
    write(profile / "world_backups/old/GPROG.DAT", "old");
    assert(acv::export_save_profile_zip(profile, bad, {}, nullptr, &err));
    assert(acv::inspect_save_backup_zip(bad, &manifest, &err));
    assert(manifest.is_world);
    assert(acv::import_save_backup_zip(bad, root, "legacy-world", false, nullptr, nullptr, &err));
    assert(fs::exists(root / "legacy-world/world_synced.marker"));
    for (const auto &name : {"../escape", "CON", "x/y", "a\\b", "a:", ".", ""})
        assert(!acv::import_save_backup_zip(archive, root, name, false, nullptr, nullptr, &err));
    fs::create_directory(root / ".acv-profile-operation.lock");
    assert(!acv::import_save_backup_zip(archive, root, "locked", false, nullptr, nullptr, &err));
    fs::remove(root / ".acv-profile-operation.lock");
#ifndef _WIN32
    fs::create_directory_symlink(root / "restored", root / "symlink");
    assert(!acv::import_save_backup_zip(archive, root, "symlink", true, nullptr, nullptr, &err));
    fs::create_directory_symlink(root, t.root / "root-link");
    assert(!acv::import_save_backup_zip(archive, t.root / "root-link", "via-link", false, nullptr,
                                        nullptr, &err));
    fs::create_symlink(profile / "PARAM.SFO", profile / "link");
    assert(!acv::export_save_profile_zip(profile, bad, {}, nullptr, &err));
    fs::remove(profile / "link");
    fs::create_symlink(t.root / "nonexistent", t.root / "out-link");
    assert(!acv::export_save_profile_zip(profile, t.root / "out-link", {}, nullptr, &err));
    assert(fs::is_symlink(t.root / "out-link"));
#endif
    /* ACVD 7-folder profile backup & restore round-trip (GPROG.DAT = 0x16B38 + UNAC/DESIGN/PAINT) */
    {
        auto vd_prof = t.root / "vd_profile";
        Bytes vd_gprog(0x16B38u, 0u);
        put_be(vd_gprog.data() + 0x14u, 100000u, 4);
        put_be(vd_gprog.data() + 0x18u, 500000u, 4);
        put_be(vd_gprog.data() + 0x4A38u, 800u, 4);
        Bytes vd_design(0xA698u, 0u);
        Bytes vd_unac(0xD338u, 0x2Au);
        write(vd_prof / "BLUS31194GAME20C8/GPROG.DAT", vd_gprog);
        write(vd_prof / "BLUS31194GAME20C8/DESIGN.DAT", vd_design);
        write(vd_prof / "BLUS31194GAME20C8/AI000.DAT", vd_unac);
        write(vd_prof / "BLUS31194PAINT2014/PAINT.DAT", "paint");
        write(vd_prof / "BLUS31194DESIGN2064/DESDOC.DAT", "desdoc");
        write(vd_prof / "BLUS31194UNAC064/UNAC.DAT", "unac");
        write(vd_prof / "BLUS31194CUSMAP064/CUSMAP.DAT", "cusmap");
        write(vd_prof / "BLUS31194VSLOG064/VSLOG.DAT", "vslog");
        write(vd_prof / "BLUS31194SSIMAGE064/SS000.DAT", "ss");
        auto vd_zip = t.root / "vd_backup.zip";
        acv::BackupSummary vd_sum;
        acv::BackupManifest vd_man;
        assert(acv::export_save_profile_zip(vd_prof, vd_zip, {"acvd_pilot"}, &vd_sum, &err));
        assert(vd_sum.file_count == 9u);
        assert(acv::inspect_save_backup_zip(vd_zip, &vd_man, &err));
        assert(vd_man.files.size() == 9u);
        assert(acv::import_save_backup_zip(vd_zip, root, "vd-restored", false, nullptr, nullptr, &err));
        assert(read_file(root / "vd-restored/BLUS31194GAME20C8/GPROG.DAT", 0x16B38u) == vd_gprog);
        assert(read_file(root / "vd-restored/BLUS31194GAME20C8/AI000.DAT", 0xD338u) == vd_unac);
        assert(fs::is_regular_file(root / "vd-restored/BLUS31194UNAC064/UNAC.DAT"));

        /* Wave 3 Seam 3: world_title=acvd marker & cross-title WORLD replacement rejection */
        const std::string vd_marker =
            "world_synced=1\nworld_account=Raven\nworld_host=vd.overed.link\nworld_title=acvd\n";
        write(vd_prof / "world_synced.marker", vd_marker);
        auto vd_world_zip = t.root / "vd_world.zip";
        assert(acv::export_save_profile_zip(vd_prof, vd_world_zip, {"acvd_world"}, nullptr, &err));
        acv::BackupManifest vd_wman;
        assert(acv::inspect_save_backup_zip(vd_world_zip, &vd_wman, &err));
        assert(vd_wman.is_world && vd_wman.world_title == "acvd" &&
               vd_wman.world_account == "Raven" && vd_wman.world_host == "vd.overed.link");
        assert(acv::import_save_backup_zip(vd_world_zip, root, "vd-world", false, nullptr, nullptr, &err));
        /* Same-title ACVD replacement succeeds */
        assert(acv::import_save_backup_zip(vd_world_zip, root, "vd-world", true, nullptr, nullptr, &err));
        /* Cross-title replacement (ACV WORLD snapshot over ACVD WORLD slot with same account/host) MUST fail */
        write(root / "vd-world/world_synced.marker",
              "world_synced=1\nworld_account=Raven\nworld_host=vd.overed.link\n");
        assert(!acv::import_save_backup_zip(vd_world_zip, root, "vd-world", true, nullptr, nullptr, &err));
        assert(err.find("title") != std::string::npos);
    }
    std::cout << "Save backup tests passed\n";
}

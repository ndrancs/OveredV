#include "overed_hub_manifest.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

static void make_dummy_exe(const fs::path& p)
{
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << "#!/bin/sh\nexit 0\n";
    out.close();
#ifndef _WIN32
    assert(chmod(p.c_str(), 0755) == 0);
#endif
}

int main()
{
    const fs::path tmp = fs::temp_directory_path() / ("overed_hub_manifest_test_" + std::to_string(
#ifdef _WIN32
        4242
#else
        static_cast<unsigned long>(getpid())
#endif
    ));
    fs::remove_all(tmp);
    fs::create_directories(tmp);

    const fs::path vd_dir = tmp / "OveredVD";
    const fs::path v_dir  = tmp / "OveredV" / "work" / "build_host";
    fs::create_directories(v_dir);
    const fs::path vd_exe = vd_dir / "run.sh";
    make_dummy_exe(vd_exe);

    /* 1. Valid manifest with relative executable resolves cleanly */
    {
        const std::string json =
            R"({"id":"acvd","title_line1":"ARMORED CORE","title_line2":"VERDICT DAY","version":"v0.1.0-alpha","executable":"./run.sh","working_dir":".","args":["--from-hub"]})";
        acv::OveredTitleManifest m;
        assert(acv::parse_overed_title_manifest(json, vd_dir.string(), m, true));
        assert(m.available);
        assert(m.id == "acvd");
        assert(m.title_line1 == "ARMORED CORE");
        assert(m.title_line2 == "VERDICT DAY");
        assert(m.version == "v0.1.0-alpha");
        assert(m.executable_path == (vd_dir / "run.sh").lexically_normal().string());
        assert(m.args.size() == 1 && m.args[0] == "--from-hub");
    }

    /* 2. Rejects bad IDs, control characters, missing executables, and symlinks */
    {
        acv::OveredTitleManifest m;
        assert(!acv::parse_overed_title_manifest(R"({"id":"../bad","executable":"./run.sh"})", vd_dir.string(), m, false));
        assert(!acv::parse_overed_title_manifest(R"({"id":"acvd","executable":"./does_not_exist"})", vd_dir.string(), m, true));
        assert(!acv::parse_overed_title_manifest("{broken", vd_dir.string(), m, false));
#ifndef _WIN32
        const fs::path sym = vd_dir / "sym_run.sh";
        fs::create_symlink(vd_exe, sym);
        assert(!acv::parse_overed_title_manifest(R"({"id":"acvd","executable":"./sym_run.sh"})", vd_dir.string(), m, true));
#endif
    }

    /* 3. Sibling discovery finds ../OveredVD/overedvd.manifest.json from work/build_host */
    {
        std::ofstream mf(vd_dir / "overedvd.manifest.json");
        mf << R"({"id":"acvd","title_line1":"ARMORED CORE","title_line2":"VERDICT DAY","version":"v0.1.0","executable":"./run.sh","working_dir":"."})";
        mf.close();

        acv::OveredTitleManifest found;
        assert(acv::discover_sibling_title_manifest("acvd", v_dir.string(), (tmp / "OveredV" / "gamedata").string(), found));
        assert(found.available && found.id == "acvd");
        assert(found.executable_path == vd_exe.lexically_normal().string());

        /* Absent title returns false cleanly (keeps Coming Soon) */
        acv::OveredTitleManifest missing;
        assert(!acv::discover_sibling_title_manifest("ac4a", v_dir.string(), (tmp / "OveredV" / "gamedata").string(), missing));
        assert(!missing.available);
    }

    /* 4. Isolated directory with no sibling manifest returns false safely */
    {
        acv::OveredTitleManifest none;
        assert(!acv::discover_sibling_title_manifest(
            "acvd", (tmp / "iso1" / "iso2" / "iso3" / "iso4" / "empty_only").string(), "", none));
        assert(!none.available);
    }

    fs::remove_all(tmp);
    std::printf("ALL OVERED HUB MANIFEST TESTS PASSED!\n");
    return 0;
}

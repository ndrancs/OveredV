cmake_minimum_required(VERSION 3.20)
project(OveredV
    VERSION 0.9.15
    LANGUAGES C CXX
    DESCRIPTION "OveredV - Armored Core V (BETA) & Armored Core: Verdict Day (BETA) static recompilation"
)

# ---------------------------------------------------------------------------
# Standards
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Prefer Ninja if available
if(NOT CMAKE_GENERATOR MATCHES "Ninja" AND NOT DEFINED ENV{CMAKE_GENERATOR})
    message(STATUS "Tip: use -G Ninja for faster builds")
endif()

# ---------------------------------------------------------------------------
# The two directories this project is built from
# ---------------------------------------------------------------------------
# PS3RECOMP_DIR is the toolkit checkout: include/, runtime/, libs/, tools/.
# RECOMP_DIR is where the lifter's output for THIS game lives. They are
# separate on purpose -- a port keeps its generated code in its own tree and
# points at whatever toolkit checkout it is building against:
#
#   cmake -B build -G Ninja \
#         -DPS3RECOMP_DIR=/path/to/ps3recomp \
#         -DRECOMP_DIR=/path/to/my_game/recompiled
#
option(OVEREDV_SPLIT "Build clean-room OveredV host (loads overedv_game.so/.dll at runtime; needs zero game files)" OFF)

if(NOT DEFINED PS3RECOMP_DIR)
    # Default: this project is still sitting inside ps3recomp/templates/project/
    get_filename_component(PS3RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../" ABSOLUTE)
endif()
get_filename_component(PS3RECOMP_DIR "${PS3RECOMP_DIR}" ABSOLUTE)

set(RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../work/recomp" CACHE PATH
    "Directory holding the lifter's output: ppu_recomp.h and the lifted sources")
get_filename_component(RECOMP_DIR "${RECOMP_DIR}" ABSOLUTE)

message(STATUS "ps3recomp SDK:   ${PS3RECOMP_DIR}")
if(OVEREDV_SPLIT)
    message(STATUS "Build mode:      SPLIT HOST (clean-room; loads overedv_game at runtime)")
    set(PS3RECOMP_GAME_SPLIT ON CACHE BOOL "Build ps3recomp runtime for split host" FORCE)
    set(RECOMP_SOURCES "")
else()
    set(PS3RECOMP_GAME_SPLIT OFF CACHE BOOL "Build ps3recomp runtime for monolithic executable" FORCE)
    message(STATUS "Lifted output:   ${RECOMP_DIR}")
    if(NOT EXISTS "${RECOMP_DIR}/ppu_recomp.h")
        message(FATAL_ERROR
            "No ppu_recomp.h in ${RECOMP_DIR}.\n"
            "That header and the lifted sources beside it are what "
            "tools/ppu_lifter.py writes. Run the lifter, drop its output there, "
            "or point -DRECOMP_DIR= at wherever it already is (or pass -DOVEREDV_SPLIT=ON for a clean-room host build).")
    endif()

    # The lifted translation units. A game's lift is hundreds of generated files,
    # so they are globbed rather than listed; re-run CMake after a fresh lift.
    file(GLOB RECOMP_SOURCES CONFIGURE_DEPENDS
        "${RECOMP_DIR}/*.c"
        "${RECOMP_DIR}/*.cpp"
    )
    if(NOT RECOMP_SOURCES)
        message(FATAL_ERROR
            "${RECOMP_DIR} has a ppu_recomp.h but no .c or .cpp beside it. The "
            "lifted functions and the function table live in those; without them "
            "there is nothing to run.")
    endif()
    list(LENGTH RECOMP_SOURCES RECOMP_SOURCE_COUNT)
    message(STATUS "Lifted sources:  ${RECOMP_SOURCE_COUNT} file(s)")
endif()

# ---------------------------------------------------------------------------
# ps3recomp runtime library
# ---------------------------------------------------------------------------
# Built from source as a subdirectory rather than imported as a prebuilt
# archive. A static library carries none of its own link requirements, so an
# imported one arrives without SDL2, pthreads, the Metal frameworks or the
# Winsock/XInput imports -- the link then fails on every platform for a
# different reason. add_subdirectory hands all of that over with the target.
add_subdirectory("${PS3RECOMP_DIR}" "${CMAKE_BINARY_DIR}/ps3recomp_sdk"
                 EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# The HLE NID table
# ---------------------------------------------------------------------------
# Maps each firmware import NID onto the handler in the runtime that answers
# it. A port may keep a hand-curated one beside its lift; otherwise generate
# the canonical every-module table, which is what the toolkit's own boot
# harness uses.
if(EXISTS "${RECOMP_DIR}/ppu_hle_nids.cpp")
    set(HLE_NID_TABLE "${RECOMP_DIR}/ppu_hle_nids.cpp")
    message(STATUS "HLE NID table:   ${HLE_NID_TABLE}")
else()
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(HLE_NID_TABLE "${CMAKE_CURRENT_BINARY_DIR}/ppu_hle_nids.cpp")
    file(GLOB _HLE_NID_SOURCES CONFIGURE_DEPENDS "${PS3RECOMP_DIR}/libs/*/*.c")
    add_custom_command(
        OUTPUT "${HLE_NID_TABLE}"
        COMMAND "${Python3_EXECUTABLE}"
                "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                --out "${HLE_NID_TABLE}" --all
        DEPENDS "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
                "${PS3RECOMP_DIR}/tools/nid_database.py"
                ${_HLE_NID_SOURCES}
        COMMENT "Generating the HLE NID -> handler table")
    message(STATUS "HLE NID table:   generated (every module)")
endif()

# ---------------------------------------------------------------------------
# The game executable
# ---------------------------------------------------------------------------
# The PPU boot scaffold is compiled here rather than taken from the runtime
# library: every one of these files #includes the lifter's per-game
# ppu_recomp.h, so they can only be built against a particular lift.
set(PS3RECOMP_SCAFFOLD
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
)

# ---------------------------------------------------------------------------
# Lifted SPU images (optional)
# ---------------------------------------------------------------------------
# A title that runs SPU work gets its images lifted into <SPU_DIR>/<image>/ by
# tools/spu_lifter.py, with a registration TU generated by
# tools/build_spu_workloads.py. cellSpurs dispatches them by content
# fingerprint, so the generated table is keyed to the images THIS build ships:
# a table generated from another release registers signatures that can never
# match, which is worse than shipping none. Both the table and the job-module
# registry self-register from constructors and are therefore optional -- a tree
# that has not lifted its SPU images yet configures and links without them.
set(SPU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../work/spu-lifted" CACHE PATH
    "Directory holding the lifted SPU images (<SPU_DIR>/<image>/spu_recomp.c)")
option(PORT_ENABLE_SPU "Compile and register the title's lifted SPU images" ON)

set(SPU_SOURCES "")
set(PRX_SOURCES "")
set(ACV_SPU_HOOK_SOURCES "")
set(ACV_SPLIT_HOST_SOURCES "")

if(OVEREDV_SPLIT)
    list(APPEND ACV_SPLIT_HOST_SOURCES
        "${PS3RECOMP_DIR}/runtime/ppu/game_host.c"
        "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c"
        acv_game_host.cpp
        acv_game_title.c
        acv_jq_native.c
        titles/acvd/acvd_camera.cpp
        titles/acvd/acvd_devtools.cpp
        titles/acvd/acvd_fps.cpp
        titles/acvd/acvd_game_host.cpp
        titles/acvd/acvd_ui_mouse.cpp
        titles/acvd/acvd_welcome.cpp
        titles/acvd/acvd_world.cpp
    )
else()
    if(PORT_ENABLE_SPU)
        file(GLOB SPU_LIFTED CONFIGURE_DEPENDS "${SPU_DIR}/*/spu_recomp.c")
        if(SPU_LIFTED)
            list(LENGTH SPU_LIFTED SPU_IMAGE_COUNT)
            message(STATUS "Lifted SPU:      ${SPU_IMAGE_COUNT} image(s)")
            # The musttail indirect-branch fast path. Excluded from the runtime
            # library on purpose (see the SDK root CMakeLists): it must be built
            # here, by clang, or the tail call degrades to a plain call and a guest
            # loop that branches indirectly walks the thread stack off its guard
            # page a few thousand iterations in.
            list(APPEND SPU_SOURCES ${SPU_LIFTED}
                 "${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c")
            # Generated beside the lift; each is present only once its generator
            # has been run, so each is included only if it is actually here.
            foreach(gen IN ITEMS spu_workloads.c jobmods_register.c taskset_policy_bytes.c)
                if(EXISTS "${SPU_DIR}/${gen}")
                    list(APPEND SPU_SOURCES "${SPU_DIR}/${gen}")
                else()
                    message(STATUS "  (no ${gen} -- not registered)")
                endif()
            endforeach()
        else()
            message(STATUS "Lifted SPU:      none found in ${SPU_DIR}")
        endif()
    endif()

    # Lifted firmware modules (optional, firmware-derived, in work/): libsre (SPURS kernel) and
    # libspurs_jq (JobQueue), lifted by lift_prx.py + ppu_lifter.py --raw, plus the glue
    # scripts/gen_prx_glue.py writes. Loaded at run time only with LIBSRE_LLE=1.
    foreach(mod IN ITEMS libsre libspurs_jq)
        file(GLOB PRX_LIFTED CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../work/${mod}/lifted/*.cpp")
        list(APPEND PRX_SOURCES ${PRX_LIFTED})
    endforeach()
    if(PRX_SOURCES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../work/gen/prx_glue.c")
        list(APPEND PRX_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/../work/gen/prx_glue.c")
        message(STATUS "Firmware LLE:    ${PRX_SOURCES}")
    else()
        set(PRX_SOURCES "")
        message(STATUS "Firmware LLE:    none (no work/<module>/lifted + work/gen/prx_glue.c)")
    endif()

    list(APPEND ACV_SPU_HOOK_SOURCES acv_ppu_hooks.c)
    if(PORT_ENABLE_SPU AND SPU_SOURCES)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../work/spu-lifted/spu_0001_at_01A20380/spu_recomp.c" OR
           EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c")
            list(APPEND ACV_SPU_HOOK_SOURCES acv_spu_hooks.c acv_jq_native.c)
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../work/spu-lifted/jq_edgegeom_a/spu_recomp.c" AND
           EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../work/spu-lifted/jq_edgegeom_b/spu_recomp.c")
            list(APPEND ACV_SPU_HOOK_SOURCES acv_edge_hooks.c)
            if(NOT "acv_jq_native.c" IN_LIST ACV_SPU_HOOK_SOURCES)
                list(APPEND ACV_SPU_HOOK_SOURCES acv_jq_native.c)
            endif()
        endif()
    endif()
endif()

# Layer 1: Shared title-agnostic Overed Hub / UI / Config / Network core
set(OVERED_CORE_SOURCES
    acv_config.cpp
    acv_diagnostics.cpp
    acv_input.cpp
    acv_ui_mouse.cpp
    acv_glyphs.cpp
    acv_updater.cpp
    acv_discord.cpp
    acv_tactical_map.cpp
    acv_emblem_tex.cpp
    acv_jpgenc.cpp
    acv_social.cpp
    acv_menu.cpp
    acv_shader_prework.cpp
    acv_save_pvp.cpp
    acv_save_backup.cpp
    acv_share_codes.cpp
    acv_sortie_telemetry.cpp
    acv_cjk_font.cpp
    acv_i18n.cpp
    acv_overlay_d3d12.c
    acv_ac_preview_d3d12.c
)

# Layer 2: Thin Armored Core V (BLUS30516 v01.03) title adapter
set(OVERED_ACV_SOURCES
    stubs.cpp
    acv_ac_loadout.cpp
    acv_flver_loader.cpp
    acv_camera.cpp
    acv_decal_fix.cpp
    acv_devtools.cpp
    acv_entity_safety.cpp
    acv_fps.cpp
    acv_mo_sync.cpp
    acv_welcome.cpp
    acv_world.cpp
    acv_visual_clarity.cpp
)

add_executable(${PROJECT_NAME}
    ${PRX_SOURCES}
    "${PS3RECOMP_DIR}/runtime/ppu/tests/boot_main.cpp"   # the instrumented harness, not the template main.cpp
    ${OVERED_CORE_SOURCES}
    ${OVERED_ACV_SOURCES}
    ${ACV_SPLIT_HOST_SOURCES}
    ${ACV_SPU_HOOK_SOURCES}
    ${PS3RECOMP_SCAFFOLD}
    ${HLE_NID_TABLE}
    ${RECOMP_SOURCES}
    ${SPU_SOURCES}
)

if(OVEREDV_SPLIT)
    if(WIN32)
        set(_acv_game_mod "overedv_game.dll")
    else()
        set(_acv_game_mod "overedv_game.so")
    endif()
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        PS3_GAME_SPLIT
        DS_NO_SHADOW_STACK
        PS3_GAME_MODULE_NAME="${_acv_game_mod}"
        PS3_GAME_MODULE_INIT="overedv_game_init"
    )
    if(MSVC)
        target_compile_options(${PROJECT_NAME} PRIVATE
            "/FI${PS3RECOMP_DIR}/include/ps3emu/game_split.h"
        )
    else()
        target_compile_options(${PROJECT_NAME} PRIVATE
            -include "${PS3RECOMP_DIR}/include/ps3emu/game_split.h"
        )
    endif()
    if(NOT WIN32)
        target_link_libraries(${PROJECT_NAME} PRIVATE ${CMAKE_DL_LIBS})
    endif()
    if(MSVC)
        set_source_files_properties("${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c" PROPERTIES
            COMPILE_OPTIONS "/O2"
        )
    else()
        set_source_files_properties("${PS3RECOMP_DIR}/runtime/spu/spu_dispatch_mt.c" PROPERTIES
            COMPILE_OPTIONS "-O2"
        )
    endif()
endif()

# The lifted SPU sources use bare #include "spu_context.h". Scope that include
# directory (and their flags) to those TUs alone: adding it to the whole target
# changes the compile command of every lifted PPU TU, and those are large enough
# that the needless rebuild is measured in tens of minutes.
#   SPU_USE_DISPATCH_MT -- route SPU_IB_DISPATCH through the musttail path.
#   -O2                 -- the target-wide -O1 exists for the huge PPU TUs; the
#                          SPU sources are small and decode-hot, so they get
#                          full optimization. The last -O on the line wins.
if(SPU_SOURCES)
    set_source_files_properties(${SPU_SOURCES} PROPERTIES
        INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/runtime/spu"
        COMPILE_DEFINITIONS SPU_USE_DISPATCH_MT)
    if(NOT MSVC OR CMAKE_C_COMPILER_ID MATCHES "Clang")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
            set(_acv_fma_default OFF)
            if(EXISTS "/proc/cpuinfo")
                file(READ "/proc/cpuinfo" _acv_cpuinfo LIMIT 4096)
                if(_acv_cpuinfo MATCHES "[ \t]fma([ \t\r\n]|$)")
                    set(_acv_fma_default ON)
                endif()
            elseif(WIN32)
                # Windows x86_64 hosts lack /proc/cpuinfo; default FMA on to match
                # overedv_builder.py (every x86_64 CPU since Haswell/Piledriver supports FMA3).
                set(_acv_fma_default ON)
            endif()
            option(ACV_ENABLE_FMA "Enable x86_64 FMA for lifted SPU code (requires FMA-capable host CPU)" ${_acv_fma_default})
            if(MSVC)
                # clang-cl on Windows requires /clang: prefix for GCC/Clang driver flags.
                set(_acv_spu_daz "-DSPU_MXCSR_DAZ_FTZ" "/clang:-fdenormal-fp-math=positive-zero")
                if(ACV_ENABLE_FMA)
                    set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "/clang:-O3;/clang:-msse4.1;/clang:-mfma;/clang:-mprefer-vector-width=128;${_acv_spu_daz}")
                    if("acv_edge_hooks.c" IN_LIST ACV_SPU_HOOK_SOURCES)
                        set_source_files_properties(acv_edge_hooks.c PROPERTIES COMPILE_OPTIONS "/clang:-O3;/clang:-msse4.1;/clang:-mfma;/clang:-mprefer-vector-width=128")
                    endif()
                else()
                    set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "/clang:-O3;/clang:-msse4.1;${_acv_spu_daz}")
                    if("acv_edge_hooks.c" IN_LIST ACV_SPU_HOOK_SOURCES)
                        set_source_files_properties(acv_edge_hooks.c PROPERTIES COMPILE_OPTIONS "/clang:-O3;/clang:-msse4.1")
                    endif()
                endif()
                if("acv_spu_hooks.c" IN_LIST ACV_SPU_HOOK_SOURCES)
                    if(ACV_ENABLE_FMA)
                        set_source_files_properties(acv_spu_hooks.c PROPERTIES COMPILE_OPTIONS "/clang:-O3;/clang:-msse4.1;/clang:-mfma;/clang:-mprefer-vector-width=128")
                    else()
                        set_source_files_properties(acv_spu_hooks.c PROPERTIES COMPILE_OPTIONS "/clang:-O3;/clang:-msse4.1")
                    endif()
                endif()
            else()
                set(_acv_spu_daz "-DSPU_MXCSR_DAZ_FTZ")
                if(CMAKE_C_COMPILER_ID MATCHES "Clang")
                    list(APPEND _acv_spu_daz "-fdenormal-fp-math=positive-zero")
                endif()
                if(ACV_ENABLE_FMA)
                    set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O3;-msse4.1;-mfma;-mprefer-vector-width=128;${_acv_spu_daz}")
                    if("acv_edge_hooks.c" IN_LIST ACV_SPU_HOOK_SOURCES)
                        set_source_files_properties(acv_edge_hooks.c PROPERTIES COMPILE_OPTIONS "-O3;-msse4.1;-mfma;-mprefer-vector-width=128")
                    endif()
                else()
                    set_source_files_properties(${SPU_SOURCES} PROPERTIES COMPILE_OPTIONS "-O3;-msse4.1;${_acv_spu_daz}")
                    if("acv_edge_hooks.c" IN_LIST ACV_SPU_HOOK_SOURCES)
                        set_source_files_properties(acv_edge_hooks.c PROPERTIES COMPILE_OPTIONS "-O3;-msse4.1")
                    endif()
                endif()
                if("acv_spu_hooks.c" IN_LIST ACV_SPU_HOOK_SOURCES)
                    if(ACV_ENABLE_FMA)
                        set_source_files_properties(acv_spu_hooks.c PROPERTIES COMPILE_OPTIONS "-O3;-msse4.1;-mfma;-mprefer-vector-width=128")
                    else()
                        set_source_files_properties(acv_spu_hooks.c PROPERTIES COMPILE_OPTIONS "-O3;-msse4.1")
                    endif()
                endif()
            endif()
        else()
            if(MSVC)
                set_source_files_properties(${SPU_SOURCES} ${ACV_SPU_HOOK_SOURCES} PROPERTIES COMPILE_OPTIONS "/O2")
            else()
                set_source_files_properties(${SPU_SOURCES} ${ACV_SPU_HOOK_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")
            endif()
        endif()
    endif()
endif()

# app.rc carries the icon and version block; overedv.manifest enables UTF-8 ACP,
# PerMonitorV2 DPI awareness, and LongPath support on Windows 10/11 unconditionally.
if(WIN32)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/overedv.manifest")
        target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/overedv.manifest")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app.rc" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/overedv.ico")
        target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
    endif()
endif()

# Propagate SDL2 include directories specifically to acv_input.cpp (ps3recomp_runtime
# links SDL2 PRIVATE, so non-standard prefixes like Homebrew/Nix need the header path
# without altering compile flags on the lifted PPU translation units).
if(NOT WIN32)
    find_package(SDL2 QUIET)
    if(SDL2_FOUND)
        if(TARGET SDL2::SDL2)
            get_target_property(_acv_sdl2_inc SDL2::SDL2 INTERFACE_INCLUDE_DIRECTORIES)
            if(_acv_sdl2_inc)
                set_source_files_properties(acv_input.cpp PROPERTIES INCLUDE_DIRECTORIES "${_acv_sdl2_inc}")
            endif()
        elseif(SDL2_INCLUDE_DIRS)
            set_source_files_properties(acv_input.cpp PROPERTIES INCLUDE_DIRECTORIES "${SDL2_INCLUDE_DIRS}")
        endif()
    endif()
endif()

set_source_files_properties(acv_social.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/libs/network"
)
set_source_files_properties(acv_menu.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${PS3RECOMP_DIR}/libs/misc;${PS3RECOMP_DIR}/libs/network"
)

if(NOT OVEREDV_SPLIT)
    target_include_directories(${PROJECT_NAME} PRIVATE "${RECOMP_DIR}")
endif()
target_include_directories(${PROJECT_NAME} PRIVATE
    "${PS3RECOMP_DIR}/include"
    "${PS3RECOMP_DIR}/runtime/ppu"
    "${PS3RECOMP_DIR}/runtime/spu"
    "${PS3RECOMP_DIR}/runtime/memory"
    "${PS3RECOMP_DIR}/runtime/syscalls"
    "${PS3RECOMP_DIR}/runtime/platform"        # win32_compat.h and friends
    "${PS3RECOMP_DIR}/runtime/prx"             # prx_loader.h (firmware LLE glue)
    "${PS3RECOMP_DIR}/libs/video"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    ps3recomp_runtime
)

# The runtime is C++, and on Apple also Objective-C. Letting CMake infer the
# link language from the generated C would leave the C++ standard library out.
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

set_source_files_properties(acv_config.cpp PROPERTIES
    COMPILE_DEFINITIONS "ACV_DIAGNOSTICS_RUNTIME;OVEREDV_VERSION_STR=\"v${PROJECT_VERSION}-beta\""
)
set_source_files_properties(acv_welcome.cpp acv_menu.cpp PROPERTIES
    COMPILE_DEFINITIONS "OVEREDV_VERSION_STR=\"v${PROJECT_VERSION}-beta\""
)

# Windows system import libraries. dbghelp symbolizes crash-handler addresses
# against the PDB, user32 and gdi32 are what the backend's window and its GDI
# present are made of, and winmm is timeBeginPeriod. None of the four names
# anything a POSIX linker can find; the D3D12 backend's own imports come in
# through the #pragma comment(lib) in libs/video/rsx_d3d12_backend.c.
if(WIN32)
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(${PROJECT_NAME} PRIVATE
        dbghelp
        dxguid
        user32
        gdi32
        winmm
        winhttp
        shell32
        comdlg32
        ole32
        uuid
    )
    if(PS3RECOMP_STATIC_CRT)
        # Hybrid CRT: static VC++ runtime (/MT) + system UCRT (ucrt.lib) so no VC++
        # redistributable is needed and boot_main.cpp's getenv cache overrides cleanly.
        target_link_options(${PROJECT_NAME} PRIVATE
            "/NODEFAULTLIB:libucrt.lib"
            "/DEFAULTLIB:ucrt.lib"
            "/NODEFAULTLIB:msvcrt.lib"
            "/NODEFAULTLIB:msvcprt.lib"
            "/NODEFAULTLIB:vcruntime.lib"
        )
    endif()
endif()

# ---------------------------------------------------------------------------
# Compiler-specific flags
# ---------------------------------------------------------------------------
# Check MSVC first so clang-cl on Windows (which sets BOTH MSVC=TRUE and
# CMAKE_CXX_COMPILER_ID=Clang) receives MSVC-compatible driver flags rather
# than bare GCC flags like -fno-strict-aliasing.
if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /utf-8
        /W3 /wd4100 /wd4244 /wd4267
        /Zc:__cplusplus         # report correct __cplusplus value
    )
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # Plain MSVC cl.exe requires /experimental:c11atomics for <stdatomic.h>
        target_compile_options(${PROJECT_NAME} PRIVATE /experimental:c11atomics)
    endif()
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        _CRT_SECURE_NO_WARNINGS
    )
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -fno-strict-aliasing
    )
endif()

# The lifted translation units are machine-generated and can run to hundreds of
# thousands of lines each, so they get their own flags:
#
#   - warnings off. They are about generated code and nobody will act on them,
#     and at this volume they bury the diagnostics that matter.
#   - no floating-point contraction. arm64 fuses a multiply and an add by
#     default; a PPC fmadd is spelt as one where the lifter means one.
#   - /bigobj on MSVC. A single lifted file routinely passes the 65,536-section
#     limit of the default object format.
if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(${RECOMP_SOURCES} ${PRX_SOURCES} PROPERTIES
            COMPILE_OPTIONS "/w;/bigobj;/clang:-ffp-contract=off;/O2;/clang:-msse4.1;/clang:-fwrapv;/clang:-fno-strict-aliasing;/clang:-mllvm;/clang:-capture-tracking-max-uses-to-explore=4096")
    else()
        set_source_files_properties(${RECOMP_SOURCES} ${PRX_SOURCES} PROPERTIES
            COMPILE_OPTIONS "/w;/bigobj")
    endif()
else()
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(${RECOMP_SOURCES} ${PRX_SOURCES} PROPERTIES
            COMPILE_OPTIONS "-w;-ffp-contract=off;-O2;-msse4.1;-fwrapv;-fno-strict-aliasing;-mllvm;-capture-tracking-max-uses-to-explore=4096")
    else()
        set_source_files_properties(${RECOMP_SOURCES} ${PRX_SOURCES} PROPERTIES
            COMPILE_OPTIONS "-w;-ffp-contract=off;-O2;-msse4.1;-fwrapv;-fno-strict-aliasing")
    endif()
endif()

# ---------------------------------------------------------------------------
# Graphical First-Run Setup Wizard (overedv-setup)
# Clean-room SDL2 GUI using port/acv_font.h (zero game files required).
# ---------------------------------------------------------------------------
if(OVEREDV_SPLIT OR NOT WIN32)
    find_package(SDL2 QUIET)
    if(SDL2_FOUND)
        if(WIN32)
            add_executable(overedv-setup WIN32 overedv_setup_gui.cpp acv_cjk_font.cpp acv_i18n.cpp)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/overedv.manifest")
                target_sources(overedv-setup PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/overedv.manifest")
            endif()
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app.rc" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/overedv.ico")
                target_sources(overedv-setup PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
            endif()
        else()
            add_executable(overedv-setup overedv_setup_gui.cpp acv_cjk_font.cpp acv_i18n.cpp)
        endif()
        target_include_directories(overedv-setup PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_compile_definitions(overedv-setup PRIVATE "OVEREDV_VERSION_STR=\"v${PROJECT_VERSION}-beta\"")
        if(TARGET SDL2::SDL2)
            target_link_libraries(overedv-setup PRIVATE SDL2::SDL2)
        else()
            target_include_directories(overedv-setup PRIVATE ${SDL2_INCLUDE_DIRS})
            target_link_libraries(overedv-setup PRIVATE ${SDL2_LIBRARIES})
        endif()
        if(WIN32)
            target_compile_definitions(overedv-setup PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
            target_link_libraries(overedv-setup PRIVATE comdlg32 shell32 ole32 uuid user32 gdi32)
            if(MSVC)
                target_link_options(overedv-setup PRIVATE "/ENTRY:mainCRTStartup")
                if(PS3RECOMP_STATIC_CRT)
                    target_link_options(overedv-setup PRIVATE
                        "/NODEFAULTLIB:libucrt.lib"
                        "/DEFAULTLIB:ucrt.lib"
                        "/NODEFAULTLIB:msvcrt.lib"
                        "/NODEFAULTLIB:msvcprt.lib"
                        "/NODEFAULTLIB:vcruntime.lib"
                    )
                endif()
            endif()
        else()
            target_link_libraries(overedv-setup PRIVATE pthread m)
        endif()
        if(MSVC)
            target_compile_options(overedv-setup PRIVATE /utf-8 /W3 /wd4100 /Zc:__cplusplus)
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(overedv-setup PRIVATE -Wall -Wextra -Wno-unused-parameter)
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)

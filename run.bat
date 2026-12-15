@echo off
setlocal
rem Portable Windows launcher for OveredV - Armored Core V (BLUS30516 v01.03) static recompilation.
rem Optional local overrides: create gamedata\acv_paths.bat (gitignored) setting
rem RPCS3_DIR, PS3_VFS_ROOT, PS3_DEV_FLASH, or PS3_RIF_KEY.

set "DIR=%~dp0"
if "%DIR:~-1%"=="\" set "DIR=%DIR:~0,-1%"

if exist "%DIR%\gamedata\acv_paths.bat" call "%DIR%\gamedata\acv_paths.bat"

rem Auto-discover PS3_VFS_ROOT (parent directory containing PS3_GAME\)
if not defined PS3_VFS_ROOT (
    if exist "%DIR%\gamedata\PS3_GAME\PARAM.SFO" (
        set "PS3_VFS_ROOT=%DIR%\gamedata"
    ) else if exist "%DIR%\game\PS3_GAME\PARAM.SFO" (
        set "PS3_VFS_ROOT=%DIR%\game"
    ) else if defined RPCS3_DIR (
        if exist "%RPCS3_DIR%\games\Armored Core V\PS3_GAME\PARAM.SFO" (
            set "PS3_VFS_ROOT=%RPCS3_DIR%\games\Armored Core V"
        ) else if exist "%RPCS3_DIR%\games\BLUS30516\PS3_GAME\PARAM.SFO" (
            set "PS3_VFS_ROOT=%RPCS3_DIR%\games\BLUS30516"
        )
    )
)

if not defined PS3_DEV_FLASH (
    if exist "%DIR%\gamedata\dev_flash" (
        set "PS3_DEV_FLASH=%DIR%\gamedata\dev_flash"
    ) else if defined RPCS3_DIR (
        if exist "%RPCS3_DIR%\dev_flash" set "PS3_DEV_FLASH=%RPCS3_DIR%\dev_flash"
    )
)

set "EXE="
if exist "%DIR%\work\build_host\OveredV.exe" if exist "%DIR%\work\build_host\overedv_game.dll" set "EXE=%DIR%\work\build_host\OveredV.exe"
if not defined EXE if exist "%DIR%\build\OveredV.exe" set "EXE=%DIR%\build\OveredV.exe"
if not defined EXE (
    echo ERROR: Neither %DIR%\work\build_host\OveredV.exe nor %DIR%\build\OveredV.exe found.
    echo Run: python scripts\acv_setup.py --run --apply-patches
    exit /b 1
)
if not exist "%DIR%\work\game\EBOOT.elf" (
    echo ERROR: %DIR%\work\game\EBOOT.elf not found.
    echo Place your decrypted BLUS30516 v01.03 EBOOT.elf there first.
    exit /b 1
)
if not defined PS3_VFS_ROOT (
    echo ERROR: Could not locate PS3_GAME ^(BLUS30516 disc dump^).
    echo Set PS3_VFS_ROOT=C:\path\to\Armored Core V ^(parent of PS3_GAME^),
    echo or place PS3_GAME\ under %DIR%\gamedata\PS3_GAME\.
    exit /b 1
)
if not exist "%PS3_VFS_ROOT%\PS3_GAME" (
    echo ERROR: %PS3_VFS_ROOT%\PS3_GAME does not exist.
    exit /b 1
)

if not defined PS3_HDD0_ROOT set "PS3_HDD0_ROOT=%DIR%\gamedata\dev_hdd0"
if not defined PS3_HDD1_ROOT set "PS3_HDD1_ROOT=%DIR%\gamedata\dev_hdd1"
if not defined PS3_SAVEDATA_ROOT set "PS3_SAVEDATA_ROOT=%DIR%\gamedata\savedata"
if not defined PS3_SHADER_CACHE set "PS3_SHADER_CACHE=%DIR%\work\shader_cache"
if not defined PS3_TITLE set "PS3_TITLE=OveredV - Armored Core V"
if not defined PS3_VERBOSE set "PS3_VERBOSE=0"

rem Required ACV BLUS30516 v01.03 runtime settings
set "SPU_INTERP_UNLIFTED=1"
if not defined AUDIO_LAG_BLOCKS set "AUDIO_LAG_BLOCKS=2"
set "YDKJ_NO_REENTRY_ISO=1"
set "SPURS_PM_SONY_ABI=1"
set "SPURS_PM_YIELD_AFTER=64"
if not defined SPURS_BOOST_MULTI_SPUS set "SPURS_BOOST_MULTI_SPUS=4"
if not defined SPURS_ROUND_NOTIFY_SKIP set "SPURS_ROUND_NOTIFY_SKIP=40459180,01D7A980,01D7AA00"
if not defined GCM_JUMP_PARK_WAIT_MS set "GCM_JUMP_PARK_WAIT_MS=3000"
if not defined RSX_WRITE_COLOR_MAX_LOCAL_PX set "RSX_WRITE_COLOR_MAX_LOCAL_PX=65536"
set "LIBSRE_LLE=1"
set "LIBSRE_LLE_ONLY=0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F"
if not defined PS3_LIBSRE_IMAGE if exist "%DIR%\work\libsre\libsre_image.bin" set "PS3_LIBSRE_IMAGE=%DIR%\work\libsre\libsre_image.bin"
if not defined PS3_LIBSPURS_JQ_IMAGE if exist "%DIR%\work\libspurs_jq\libspurs_jq_image.bin" set "PS3_LIBSPURS_JQ_IMAGE=%DIR%\work\libspurs_jq\libspurs_jq_image.bin"

rem Optional DLC RAP -> PS3_RIF_KEY
set "RAP="
if not defined PS3_RIF_KEY (
    if exist "%DIR%\gamedata\exdata\UP0700-BLUS30516_00-ACVDLC0000010000.rap" (
        set "RAP=%DIR%\gamedata\exdata\UP0700-BLUS30516_00-ACVDLC0000010000.rap"
    ) else if exist "%PS3_HDD0_ROOT%\home\00000001\exdata\UP0700-BLUS30516_00-ACVDLC0000010000.rap" (
        set "RAP=%PS3_HDD0_ROOT%\home\00000001\exdata\UP0700-BLUS30516_00-ACVDLC0000010000.rap"
    ) else if defined RPCS3_DIR (
        if exist "%RPCS3_DIR%\dev_hdd0\home\00000001\exdata\UP0700-BLUS30516_00-ACVDLC0000010000.rap" (
            set "RAP=%RPCS3_DIR%\dev_hdd0\home\00000001\exdata\UP0700-BLUS30516_00-ACVDLC0000010000.rap"
        )
    )
)
if not defined PS3_RIF_KEY if defined RAP call :derive_rif_key "%RAP%"

if not exist "%PS3_HDD1_ROOT%" mkdir "%PS3_HDD1_ROOT%"
if not exist "%PS3_SAVEDATA_ROOT%" mkdir "%PS3_SAVEDATA_ROOT%"
if not "%PS3_SHADER_CACHE%"=="0" if not exist "%PS3_SHADER_CACHE%" mkdir "%PS3_SHADER_CACHE%"

"%EXE%" "%DIR%\work\game\EBOOT.elf" %*
exit /b %ERRORLEVEL%

:derive_rif_key
for /f "usebackq delims=" %%K in (`python -B "%DIR%\scripts\rap2rifkey.py" "%~1" --hex 2^>nul`) do set "PS3_RIF_KEY=%%K"
exit /b 0

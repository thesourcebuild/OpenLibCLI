@echo off
rem Exit codes are tested with "!errorlevel! neq 0": a program that cannot start returns a
rem negative code, which "if errorlevel 1" misses.
setlocal EnableDelayedExpansion

rem Build MicroPython's Windows port with the openlibcli module (ports\micropython), to run the
rem module tests on the PC.
rem   build_micropython_windows.bat ^<path_to_micropython^>
rem ^<path_to_micropython^> is the MicroPython source: a release's source package from
rem micropython.org/download, extracted, or a git clone with its submodules. It is only read:
rem mpy-cross and the port are built in ports\micropython\build\win32\micropython-^<version^>
rem (git-ignored), the port in windows\micropython.exe.
rem Needs gcc and mingw32-make (MinGW-w64) and python on PATH.

set "MP_DIR=%~1"
if "%MP_DIR%"=="" (
    echo Usage: build_micropython_windows.bat ^<path_to_micropython^>
    echo Example: build_micropython_windows.bat C:\micropython\micropython-1.29.0
    exit /b 1
)

if not exist "%MP_DIR%\ports\windows" (
    echo Error: Could not find ports\windows in "%MP_DIR%"
    exit /b 1
)

for %%t in (gcc mingw32-make python) do (
    where %%t >nul 2>&1
    if !errorlevel! neq 0 (
        echo Error: %%t not found in PATH.
        exit /b 1
    )
)

rem The build folder is per MicroPython version: one folder never mixes two MicroPython trees
for %%k in (MAJOR MINOR MICRO PRERELEASE) do (
    set "MP_%%k="
    for /f "tokens=3" %%v in ('findstr /b /c:"#define MICROPY_VERSION_%%k " "%MP_DIR%\py\mpconfig.h"') do set "MP_%%k=%%v"
)
if "%MP_MAJOR%"=="" (
    echo Error: Could not read the MicroPython version from "%MP_DIR%\py\mpconfig.h"
    exit /b 1
)
set "MP_VERSION=%MP_MAJOR%.%MP_MINOR%.%MP_MICRO%"
if "%MP_PRERELEASE%"=="1" set "MP_VERSION=%MP_VERSION%-preview"

rem The module folder (USER_C_MODULES) and the build folder, both in this project
for %%i in ("%~dp0..\ports\micropython") do set "MOD_DIR=%%~fi"
set "OUT=%MOD_DIR%\build\win32\micropython-%MP_VERSION%"

rem MicroPython's build scripts are Python: no bytecode caches in the MicroPython tree
set PYTHONDONTWRITEBYTECODE=1

echo MicroPython %MP_VERSION%: %MP_DIR%
echo Module: %MOD_DIR%

echo Building mpy-cross in %OUT%\mpy-cross ...
mingw32-make -C "%MP_DIR%\mpy-cross" -j%NUMBER_OF_PROCESSORS% BUILD="%OUT:\=/%/mpy-cross"
if !errorlevel! neq 0 (
    echo Error: mpy-cross build failed.
    exit /b 1
)

echo Building the Windows port in %OUT%\windows ...
mingw32-make -C "%MP_DIR%\ports\windows" -j%NUMBER_OF_PROCESSORS% BUILD="%OUT:\=/%/windows" MICROPY_MPYCROSS="%OUT:\=/%/mpy-cross/mpy-cross.exe" USER_C_MODULES="%MOD_DIR:\=/%"
if !errorlevel! neq 0 (
    echo Error: Build failed.
    exit /b 1
)

echo Build successful.
echo MicroPython: %OUT%\windows\micropython.exe

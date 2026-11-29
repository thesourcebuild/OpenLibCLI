@echo off
rem Exit codes are tested with "!errorlevel! neq 0": a program that cannot start, and ninja when
rem one of its commands fails that way, return a negative code, which "if errorlevel 1" misses.
setlocal EnableDelayedExpansion

rem Build MicroPython rp2 firmware with the openlibcli module (ports\micropython).
rem   build_micropython_rp2.bat ^<path_to_micropython_repo^> [board_name]
rem Needs arm-none-eabi-gcc, cmake and ninja on PATH, and a pre-built
rem ^<micropython^>\mpy-cross\mpy-cross.exe (see ports\micropython\README.md). A pre-built
rem ^<micropython^>\picotool.exe is used when present. The build goes to
rem ^<micropython^>\ports\rp2\build-^<board^>, one folder per board as MicroPython's own build does.

set "MP_DIR=%~1"
if "%MP_DIR%"=="" (
    echo Usage: build_micropython_rp2.bat ^<path_to_micropython_repo^> [board_name]
    echo Example: build_micropython_rp2.bat C:\micropython RPI_PICO_W
    exit /b 1
)

set "BOARD=%~2"
if "%BOARD%"=="" (
    set "BOARD=RPI_PICO"
)

if not exist "%MP_DIR%\ports\rp2" (
    echo Error: Could not find ports\rp2 in "%MP_DIR%"
    exit /b 1
)

rem Get the absolute path of the ports/micropython directory in this project
set "USER_MOD_DIR=%~dp0..\ports\micropython"
for %%i in ("%USER_MOD_DIR%") do set "ABS_USER_MOD_DIR=%%~fi"

echo Absolute module path: %ABS_USER_MOD_DIR%

for %%t in (arm-none-eabi-gcc cmake ninja) do (
    where %%t >nul 2>&1
    if !errorlevel! neq 0 (
        echo Error: %%t not found in PATH.
        exit /b 1
    )
)

if not exist "%MP_DIR%\mpy-cross\mpy-cross.exe" (
    echo Error: %MP_DIR%\mpy-cross\mpy-cross.exe not found: build mpy-cross first ^(ports\micropython\README.md^).
    exit /b 1
)
set "MICROPY_MPYCROSS=%MP_DIR:\=/%/mpy-cross/mpy-cross.exe"

rem A pre-built picotool next to MicroPython saves building it with the firmware. It must be
rem able to start: built against the MinGW runtime, it needs that runtime's DLLs first on PATH.
set "PICOTOOL_ARG="
if exist "%MP_DIR%\picotool.exe" (
    "%MP_DIR%\picotool.exe" version >nul 2>&1
    if !errorlevel! neq 0 (
        echo Error: %MP_DIR%\picotool.exe does not start ^(its MinGW runtime DLLs, libstdc++-6.dll and
        echo libgcc_s_seh-1.dll, are missing from PATH or come from another MinGW^). Put the DLLs it
        echo was built with next to it, or remove it to have the firmware build make its own.
        exit /b 1
    )
    set PICOTOOL_ARG=-DPICOTOOL_EXECUTABLE="%MP_DIR:\=/%/picotool.exe"
)

set "BUILD=build-%BOARD%"
echo Building RP2 (%BOARD%) firmware in ports\rp2\%BUILD% ...
cd /d "%MP_DIR%\ports\rp2"

cmake -G Ninja -S . -B "%BUILD%" -DMICROPY_BOARD="%BOARD%" -DUSER_C_MODULES="%ABS_USER_MOD_DIR:\=/%" -DMICROPY_PY_BTREE=OFF %PICOTOOL_ARG%
if !errorlevel! neq 0 (
    echo Error: CMake configuration failed.
    exit /b 1
)

ninja -C "%BUILD%"
if !errorlevel! neq 0 (
    echo Error: Build failed.
    exit /b 1
)

echo Build successful.
echo Firmware created at: %MP_DIR%\ports\rp2\%BUILD%\firmware.uf2

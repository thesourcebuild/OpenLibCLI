@echo off
rem Exit codes are tested with "!errorlevel! neq 0": a program that cannot start returns a
rem negative code, which "if errorlevel 1" misses.
setlocal EnableDelayedExpansion

rem Build MicroPython rp2 firmware with the openlibcli module (ports\micropython) from Windows.
rem   build_micropython_rp2.bat ^<path_to_micropython^> [board_name]
rem MicroPython builds its firmware on Linux: its rp2 build cannot run in cmd.exe. This runs
rem scripts/build_micropython_rp2.sh in WSL, with this checkout and the MicroPython source as
rem WSL sees them; that script lists what WSL needs. The firmware is built in
rem ports\micropython\build\linux\micropython-^<version^>\rp2-^<board^> (git-ignored).

if "%~1"=="" (
    echo Usage: build_micropython_rp2.bat ^<path_to_micropython^> [board_name]
    echo Example: build_micropython_rp2.bat C:\micropython\micropython-1.29.0 RPI_PICO_W
    exit /b 1
)
set "MP_DIR=%~f1"

if not exist "%MP_DIR%\ports\rp2" (
    echo Error: Could not find ports\rp2 in "%MP_DIR%"
    exit /b 1
)

where wsl >nul 2>&1
if !errorlevel! neq 0 (
    echo Error: wsl not found: the firmware is built in WSL.
    exit /b 1
)

rem Started with -e (no shell in between), so the paths reach wslpath and the script as they are
set "SCRIPT="
set "WSL_MP_DIR="
for /f "delims=" %%p in ('wsl -e wslpath -a "%~dp0build_micropython_rp2.sh"') do set "SCRIPT=%%p"
for /f "delims=" %%p in ('wsl -e wslpath -a "%MP_DIR%"') do set "WSL_MP_DIR=%%p"
if "%SCRIPT%"=="" (
    echo Error: WSL could not translate the paths ^(is a WSL distribution installed?^)
    exit /b 1
)
if "%WSL_MP_DIR%"=="" (
    echo Error: WSL could not translate the paths ^(is a WSL distribution installed?^)
    exit /b 1
)

wsl -e bash "%SCRIPT%" "%WSL_MP_DIR%" "%~2"
if !errorlevel! neq 0 (
    echo Error: Build failed.
    exit /b 1
)

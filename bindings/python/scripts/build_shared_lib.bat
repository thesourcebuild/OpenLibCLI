@echo off
REM Build openlibcli as a shared library for the Python ctypes binding
REM Run this from bindings\python\   e.g. scripts\build_shared_lib.bat
REM The engine comes from the repository's cli\.

setlocal
set ENGINE=..\..\cli

echo Compiling openlibcli DLL ...
gcc -std=c99 -O2 ^
    -DCLI_SHARED -DBUILD_LIB_SHARED ^
    -I"%ENGINE%" -I"%ENGINE%\config" -I"%ENGINE%\utils" ^
    -shared ^
    -o src\openlibcli\openlibcli.dll ^
    "%ENGINE%\cli.c" "%ENGINE%\utils\cli_args_parse.c" csrc\cli_py_helper.c ^
    -lws2_32

if %ERRORLEVEL% equ 0 (
    echo DLL created at src\openlibcli\openlibcli.dll
) else (
    echo Build FAILED
    exit /b 1
)

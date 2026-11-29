@echo off
setlocal
powershell -NoLogo -ExecutionPolicy Bypass -File "%~dp0build_natmod.ps1" %*
if %errorlevel% neq 0 exit /b %errorlevel%

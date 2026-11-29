param(
    [string]$MpyDir,
    [string]$Arch = "armv6m"
)

# The natmod links picolibc, which is built and used on Linux (scripts/build_picolibc_natmod.sh):
# from Windows the build runs in WSL, with this checkout and the MicroPython source as WSL sees them.
# The build's messages on stderr are shown as they are; only its exit code decides success.
#   build_natmod.ps1 <path_to_micropython> [armv6m | armv7m | armv7emsp | armv7emdp | arm-all]
if (-not $MpyDir) {
    Write-Host "Usage: build_natmod.ps1 <path_to_micropython> [armv6m | armv7m | armv7emsp | armv7emdp | arm-all]"
    Write-Host "Example: build_natmod.ps1 C:\micropython\micropython-1.29.0 arm-all"
    exit 1
}
if (-not (Test-Path -LiteralPath $MpyDir -PathType Container)) {
    Write-Error "Could not find the MicroPython source folder: $MpyDir"
    exit 1
}

# Started with -e (no shell in between), so paths reach wslpath and the script as they are
$Script = wsl -e wslpath -a ((Join-Path $PSScriptRoot "build_natmod.sh") -replace '\\', '/')
$WslMpyDir = wsl -e wslpath -a ((Resolve-Path -LiteralPath $MpyDir).Path -replace '\\', '/')

wsl -e bash "$Script" "$WslMpyDir" $Arch
if ($LASTEXITCODE -ne 0) {
    Write-Error "natmod build failed (exit code $LASTEXITCODE)"
    exit $LASTEXITCODE
}

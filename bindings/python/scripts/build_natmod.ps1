param(
    [string]$Arch = "armv6m"
)

# The natmod links picolibc, which is built and used on Linux (scripts/build_picolibc_natmod.sh):
# from Windows the build runs in WSL, with this checkout and the MicroPython tree as WSL sees them.
# The build's messages on stderr are shown as they are; only its exit code decides success.
$MpyDir = if ($env:MPY_DIR) { $env:MPY_DIR } else { "C:/micropython" }
$Script = wsl wslpath -a ((Join-Path $PSScriptRoot "build_natmod.sh") -replace '\\', '/')
$WslMpyDir = wsl wslpath -a ($MpyDir -replace '\\', '/')

wsl env "MPY_DIR=$WslMpyDir" bash "$Script" $Arch
if ($LASTEXITCODE -ne 0) {
    Write-Error "natmod build failed (exit code $LASTEXITCODE)"
    exit $LASTEXITCODE
}

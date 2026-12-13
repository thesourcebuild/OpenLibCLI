# The Pico SDK, its toolchain and picotool as the Raspberry Pi Pico VS Code extension installs
# them (in ~/.pico-sdk), for OpenLibCLI's Pico build (CMakePresets.json: pico, pico-w, pico2,
# pico2-w). Included by the top-level CMakeLists.txt before pico_sdk_import.cmake, on each
# configure, when OPENLIBCLI_PICO_VSCODE_SDK is on (by default when PICO_SDK_PATH names no
# SDK). The extension's own pico-vscode.cmake sets PICO_SDK_PATH, PICO_TOOLCHAIN_PATH, picotool
# and pioasm from these versions: the ones each example's CMakeLists.txt names for the
# extension (examples-embedded/RPi_Pico/<example>).
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)

if(WIN32)
  set(USERHOME $ENV{USERPROFILE})
else()
  set(USERHOME $ENV{HOME})
endif()
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)

if(NOT EXISTS ${picoVscode} OR NOT EXISTS ${USERHOME}/.pico-sdk/sdk/${sdkVersion})
  message(FATAL_ERROR "No Pico SDK: install Pico SDK ${sdkVersion} with the Raspberry Pi Pico "
                      "VS Code extension, or give the SDK in PICO_SDK_PATH (its toolchain in "
                      "PICO_TOOLCHAIN_PATH, or arm-none-eabi-gcc on the PATH) in a new build "
                      "directory")
endif()
include(${picoVscode})

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Initialise pico_sdk from installed location
# (note this can come from environment, CMake cache etc)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
# Board type — the Telnet demo needs WiFi, so a W board:
#   Pico W     → pico_w   (LED on CYW43 WL GPIO)  <-- default
#   Pico 2 W   → pico2_w  (LED on CYW43 WL GPIO)
set(PICO_BOARD pico_w CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(OpenLibCLI C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# The OpenLibCLI engine, from the repository's cli/ (its full configuration, config/cli_config.h).
set(OPENLIBCLI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../cli)

# The WiFi connection manager (libs/wifi_conn_mgr, a git submodule): its Pico SDK library
# wifi_conn_mgr_pico_w. `show wifi` for the CLI comes from libs/wifi_conn_mgr_cli.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../libs/wifi_conn_mgr/ports/pico_w wifi_conn_mgr)
set(WIFI_CONN_MGR_CLI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../libs/wifi_conn_mgr_cli)

# OpenTelnet (the repository's libs/opentelnet, a git submodule): its Pico SDK library
# otelnet_pico_w (the protocol and the Pico W port, with its one-session server). The
# Telnet transport, libs/cli_transport_telnet, makes its connection the engine's.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../libs/opentelnet/ports/pico_w otelnet)
set(CLI_TRANSPORT_TELNET_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../libs/cli_transport_telnet)

# Add executable. Default name is the project name, version 0.1

add_executable(OpenLibCLI
        main.c
        cli_demo_setup.c
        ${OPENLIBCLI_DIR}/cli.c
        ${OPENLIBCLI_DIR}/utils/cli_args_parse.c
        ${WIFI_CONN_MGR_CLI_DIR}/wifi_conn_mgr_cli.c
        ${CLI_TRANSPORT_TELNET_DIR}/cli_transport_telnet.c
        )

target_include_directories(OpenLibCLI PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${OPENLIBCLI_DIR}
        ${OPENLIBCLI_DIR}/config
        ${OPENLIBCLI_DIR}/utils
        ${WIFI_CONN_MGR_CLI_DIR}
        ${CLI_TRANSPORT_TELNET_DIR}
        )

target_link_libraries(OpenLibCLI
        pico_stdlib
        pico_cyw43_arch_lwip_threadsafe_background
        wifi_conn_mgr_pico_w
        otelnet_pico_w
        hardware_watchdog
        )

# Nothing in this demo shows the engine's tick timing (cli_tick_stats_get()): left out.
target_compile_definitions(OpenLibCLI PRIVATE CLI_ENABLE_TIMMING_STATS=0)

# The CLI runs on core 0's stack, which starts at the top of the 4 KB SCRATCH_Y bank and
# grows down. A command that prints uses more than the SDK's 2 KB default with the desktop
# cli_config.h (a 1 KB output line, printf, lwIP and the USB interrupt). This reserves the
# whole bank for the stack, so the linker places nothing else in it (and a stack guard, when
# PICO_USE_STACK_GUARDS is on, goes at its bottom). It is a link-time reservation: it does
# not move or enlarge the stack itself.
target_compile_definitions(OpenLibCLI PRIVATE PICO_STACK_SIZE=0x1000)

# Enable USB CDC serial (required for stdio over USB)
pico_enable_stdio_usb(OpenLibCLI 1)
pico_enable_stdio_uart(OpenLibCLI 0)

# CYW43 support is provided by pico_cyw43_arch_lwip_threadsafe_background above.
if (PICO_CYW43_SUPPORTED)
    target_compile_definitions(OpenLibCLI PRIVATE CLI_HAS_CYW43=1)
endif()

# Generate .map file for memory analysis
target_link_options(OpenLibCLI PRIVATE "-Wl,-Map=${CMAKE_BINARY_DIR}/OpenLibCLI.map")

# create map/bin/hex/uf2 file etc.
pico_add_extra_outputs(OpenLibCLI)

# add url via pico_set_program_url


# OpenLibCLI's Raspberry Pi Pico example: Telnet (the CLI over WiFi), for the Pico W or the
# Pico 2 W. This folder is a project of its own: open it in the Raspberry Pi Pico VS Code
# extension, or configure it with the Pico SDK (PICO_SDK_PATH). OpenLibCLI's top-level
# CMakeLists.txt builds it too, with the serial example (CMakePresets.json: pico-w, pico2-w),
# and sets the SDK, the WiFi connection manager and OpenTelnet up for it then.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The Pico VS Code extension reads and rewrites the next lines, each from the start of its
# line: the SDK, toolchain and picotool it installs, and the board.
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
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/pico_sdk_import.cmake)

project(openlibcli_telnet C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# The WiFi connection manager (libs/wifi_conn_mgr, a git submodule): its Pico SDK library
# wifi_conn_mgr_pico_w.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../libs/wifi_conn_mgr/ports/pico_w wifi_conn_mgr)

# OpenTelnet (the repository's libs/opentelnet, a git submodule): its Pico SDK library
# otelnet_pico_w (the protocol and the Pico W port, with its one-session server).
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../libs/opentelnet/ports/pico_w otelnet)

endif()

# The OpenLibCLI engine, from the repository's cli/ (its full configuration, config/cli_config.h).
set(OPENLIBCLI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../cli)

# `show wifi` for the CLI, from libs/wifi_conn_mgr_cli.
set(WIFI_CONN_MGR_CLI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../libs/wifi_conn_mgr_cli)

# The Telnet transport, libs/cli_transport_telnet, makes OpenTelnet's connection the engine's.
set(CLI_TRANSPORT_TELNET_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../libs/cli_transport_telnet)

add_executable(openlibcli_telnet
        main.c
        cli_demo_setup.c
        ${OPENLIBCLI_DIR}/cli.c
        ${OPENLIBCLI_DIR}/utils/cli_args_parse.c
        ${WIFI_CONN_MGR_CLI_DIR}/wifi_conn_mgr_cli.c
        ${CLI_TRANSPORT_TELNET_DIR}/cli_transport_telnet.c
        )

target_include_directories(openlibcli_telnet PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${OPENLIBCLI_DIR}
        ${OPENLIBCLI_DIR}/config
        ${OPENLIBCLI_DIR}/utils
        ${WIFI_CONN_MGR_CLI_DIR}
        ${CLI_TRANSPORT_TELNET_DIR}
        )

target_link_libraries(openlibcli_telnet
        pico_stdlib
        pico_cyw43_arch_lwip_threadsafe_background
        wifi_conn_mgr_pico_w
        otelnet_pico_w
        hardware_watchdog
        )

# Nothing in this demo shows the engine's tick timing (cli_tick_stats_get()): left out.
target_compile_definitions(openlibcli_telnet PRIVATE CLI_ENABLE_TIMMING_STATS=0)

# The CLI runs on core 0's stack, which starts at the top of the 4 KB SCRATCH_Y bank and
# grows down. A command that prints uses more than the SDK's 2 KB default with the desktop
# cli_config.h (a 1 KB output line, printf, lwIP and the USB interrupt). This reserves the
# whole bank for the stack, so the linker places nothing else in it (and a stack guard, when
# PICO_USE_STACK_GUARDS is on, goes at its bottom). It is a link-time reservation: it does
# not move or enlarge the stack itself.
target_compile_definitions(openlibcli_telnet PRIVATE PICO_STACK_SIZE=0x1000)

# Enable USB CDC serial (required for stdio over USB)
pico_enable_stdio_usb(openlibcli_telnet 1)
pico_enable_stdio_uart(openlibcli_telnet 0)

# CYW43 support is provided by pico_cyw43_arch_lwip_threadsafe_background above.
if (PICO_CYW43_SUPPORTED)
    target_compile_definitions(openlibcli_telnet PRIVATE CLI_HAS_CYW43=1)
endif()

# create map/bin/hex/uf2 file etc. (the map: openlibcli_telnet.elf.map)
pico_add_extra_outputs(openlibcli_telnet)

# openlibcli_telnet_load: build it to load the program onto the board over USB and start it,
# as the Pico VS Code extension's Run does (picotool). The board is in BOOTSEL mode, or runs a
# program with USB stdio, such as these examples, which picotool -f restarts into BOOTSEL.
add_custom_target(openlibcli_telnet_load
        COMMAND picotool load $<TARGET_FILE:openlibcli_telnet> -fx
        COMMENT "Loading openlibcli_telnet onto the board"
        USES_TERMINAL)
add_dependencies(openlibcli_telnet_load openlibcli_telnet)

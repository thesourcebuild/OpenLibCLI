# OpenLibCLI's Raspberry Pi Pico examples, added by the top-level CMakeLists.txt when PICO_BOARD
# is set (CMakePresets.json: pico, pico-w, pico2, pico2-w), in one build: serial on every
# board, and Telnet on the boards with WiFi (Pico W, Pico 2 W). Each example's folder is also a
# project of its own (the Pico VS Code extension opens one folder per project).

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_subdirectory(serial)

# The Telnet example needs the WiFi chip (CYW43) of the W boards.
if(PICO_CYW43_SUPPORTED)
  # The WiFi connection manager (examples-embedded/libs/wifi_conn_mgr) and OpenTelnet
  # (libs/opentelnet), git submodules: their Pico SDK libraries, as the Telnet example's own
  # folder adds them.
  set(WIFI_CONN_MGR_PICO_W ${CMAKE_CURRENT_LIST_DIR}/../libs/wifi_conn_mgr/ports/pico_w)
  set(OTELNET_PICO_W ${CMAKE_CURRENT_LIST_DIR}/../../libs/opentelnet/ports/pico_w)
  if(NOT EXISTS ${WIFI_CONN_MGR_PICO_W}/CMakeLists.txt OR NOT EXISTS ${OTELNET_PICO_W}/CMakeLists.txt)
    message(FATAL_ERROR "The Telnet example needs the git submodules wifi_conn_mgr and OpenTelnet: "
                        "run git submodule update --init in OpenLibCLI's folder")
  endif()
  add_subdirectory(${WIFI_CONN_MGR_PICO_W} wifi_conn_mgr)
  add_subdirectory(${OTELNET_PICO_W} otelnet)

  add_subdirectory(telnet)
else()
  message(STATUS "OpenLibCLI: no Telnet example for ${PICO_BOARD}, a board without WiFi")
endif()

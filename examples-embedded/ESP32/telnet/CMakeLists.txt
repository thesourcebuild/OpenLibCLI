# OpenLibCLI's ESP32 example: Telnet (target esp32 unless set). Build it in this folder with
# idf.py build, or in OpenLibCLI's folder with its preset in CMakePresets.json (ESP-IDF 6):
#   idf.py --preset esp32-telnet build
# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The WiFi connection manager (libs/wifi_conn_mgr, a git submodule): its component
# wifi_conn_mgr (the core, the status lines and the ESP-IDF port). OpenTelnet (the repository's
# libs/opentelnet, a git submodule): its component otelnet (the protocol and the socket port).
# OpenLibCLI's top-level CMakeLists.txt adds the same two for the preset.
set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/../../libs/wifi_conn_mgr/ports/esp_idf/wifi_conn_mgr
    ${CMAKE_CURRENT_LIST_DIR}/../../../libs/opentelnet/ports/esp_idf/otelnet)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)
project(OpenLibCLI)

# OpenLibCLI's ESP32 example: serial (target esp32 unless set). Build it in this folder with
# idf.py build, or in OpenLibCLI's folder with its preset in CMakePresets.json (ESP-IDF 6):
#   idf.py --preset esp32-serial build
# The following lines of boilerplate have to be in your project's CMakeLists
# in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)
project(OpenLibCLI)

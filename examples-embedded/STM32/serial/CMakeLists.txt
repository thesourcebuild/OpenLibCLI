cmake_minimum_required(VERSION 3.22)

#
# This file is generated only once,
# and is not re-generated if converter is called multiple times.
#
# User is free to modify the file as much as necessary
#

# Setup compiler settings
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)


# Define the build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

# Set the project name
set(CMAKE_PROJECT_NAME OpenLibCLI)

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# Core project settings
project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

# Enable CMake support for ASM and C languages
enable_language(C ASM)

# Create an executable object type
add_executable(${CMAKE_PROJECT_NAME})

# Add STM32CubeMX generated sources
add_subdirectory(cmake/stm32cubemx)

# Link directories setup
target_link_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined library search paths
)

# The OpenLibCLI engine, from the repository's cli/. Its configuration is the embedded profile:
# Core/Inc/cli_config.h includes cli/config/cli_embedded_config.h, and
# CLI_BUILD_CONFIG_HEADER_ENABLED makes cli.h use that header (cli/config stays off the
# include path).
set(OPENLIBCLI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../cli)

# Add sources to executable
target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    # OpenLibCLI core
    ${OPENLIBCLI_DIR}/cli.c
    ${OPENLIBCLI_DIR}/utils/cli_args_parse.c
    # Serial transport
    Core/Src/circular_buffer.c
    Core/Src/cli_transport_serial.c
    # Demo setup
    Core/Src/cli_demo_setup.c
)

# Add include paths
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # OpenLibCLI core headers
    ${OPENLIBCLI_DIR}
    ${OPENLIBCLI_DIR}/utils
    # Transport and demo headers
    Core/Src
)

# Add project symbols (macros)
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined symbols
    CLI_BUILD_CONFIG_HEADER_ENABLED=1
)

# Remove wrong libob.a library dependency when using cpp files
list(REMOVE_ITEM CMAKE_C_IMPLICIT_LINK_LIBRARIES ob)

# Add linked libraries
target_link_libraries(${CMAKE_PROJECT_NAME}
    stm32cubemx

    # Add user defined libraries
)

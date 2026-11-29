# The openlibcli module, for CMake-based ports (included by ../micropython.cmake)
add_library(usermod_openlibcli INTERFACE)

# The engine is the repository's cli/
set(OPENLIBCLI_ENGINE_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../../../cli)

# Add source files
target_sources(usermod_openlibcli INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/modopenlibcli.c
    ${OPENLIBCLI_ENGINE_DIR}/cli.c
    ${OPENLIBCLI_ENGINE_DIR}/utils/cli_args_parse.c
)

# Add include directories
target_include_directories(usermod_openlibcli INTERFACE
    ${OPENLIBCLI_ENGINE_DIR}
    ${OPENLIBCLI_ENGINE_DIR}/config
    ${OPENLIBCLI_ENGINE_DIR}/utils
)

# Link the user module to the main usermod target
target_link_libraries(usermod INTERFACE usermod_openlibcli)

# The OpenLibCLI engine, from the repository's cli/ (its full configuration, config/cli_config.h).
set(OPENLIBCLI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../../cli)

idf_component_register(SRCS "main.c"
                            "cli_demo_setup.c"
                            "cli_transport_serial.c"
                            "${OPENLIBCLI_DIR}/cli.c"
                            "${OPENLIBCLI_DIR}/utils/cli_args_parse.c"
                    INCLUDE_DIRS "."
                            "${OPENLIBCLI_DIR}"
                            "${OPENLIBCLI_DIR}/config"
                            "${OPENLIBCLI_DIR}/utils"
                    REQUIRES esp_driver_uart esp_driver_usb_serial_jtag vfs esp_driver_gpio esp_timer)

# Nothing in this demo shows the engine's tick timing (cli_tick_stats_get()): left out.
target_compile_definitions(${COMPONENT_LIB} PRIVATE CLI_ENABLE_TIMMING_STATS=0)

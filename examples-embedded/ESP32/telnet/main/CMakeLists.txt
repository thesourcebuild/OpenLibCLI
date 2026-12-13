# The OpenLibCLI engine, from the repository's cli/ (its full configuration, config/cli_config.h).
set(OPENLIBCLI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../../cli)
# `show wifi`: built here, with the engine (the wifi_conn_mgr component doesn't know the CLI).
set(WIFI_CONN_MGR_CLI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../libs/wifi_conn_mgr_cli)
# The Telnet transport: an OpenTelnet connection (the otelnet component) as the engine's.
set(CLI_TRANSPORT_TELNET_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../../libs/cli_transport_telnet)

idf_component_register(SRCS "main.c"
                            "cli_demo_setup.c"
                            "${OPENLIBCLI_DIR}/cli.c"
                            "${OPENLIBCLI_DIR}/utils/cli_args_parse.c"
                            "${WIFI_CONN_MGR_CLI_DIR}/wifi_conn_mgr_cli.c"
                            "${CLI_TRANSPORT_TELNET_DIR}/cli_transport_telnet.c"
                    INCLUDE_DIRS "."
                            "${OPENLIBCLI_DIR}"
                            "${OPENLIBCLI_DIR}/config"
                            "${OPENLIBCLI_DIR}/utils"
                            "${WIFI_CONN_MGR_CLI_DIR}"
                            "${CLI_TRANSPORT_TELNET_DIR}"
                    REQUIRES esp_wifi esp_netif nvs_flash esp_timer esp_driver_gpio lwip
                             wifi_conn_mgr otelnet)

# Nothing in this demo shows the engine's tick timing (cli_tick_stats_get()): left out.
target_compile_definitions(${COMPONENT_LIB} PRIVATE CLI_ENABLE_TIMMING_STATS=0)

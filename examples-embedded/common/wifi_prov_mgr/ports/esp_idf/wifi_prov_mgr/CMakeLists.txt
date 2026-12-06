# ESP-IDF component `wifi_prov_mgr` (a project adds this folder through EXTRA_COMPONENT_DIRS):
# the core, the port rules and the ESP-IDF port. The component is this folder, named after it,
# not common/wifi_prov_mgr: ESP-IDF counts every file under a component's folder as the
# component's, and `show wifi` (wifi_prov_mgr_cli.c) is built by the application, which has
# OpenLibCLI (a component can't depend on main). The other ports and tests/ are not built.
idf_component_register(SRCS "../../../wifi_prov_mgr.c"
                            "../../../wifi_prov_mgr_map.c"
                            "../wifi_prov_mgr_esp_idf.c"
                       INCLUDE_DIRS "../../.." ".."
                       REQUIRES esp_wifi esp_netif esp_event
                       # esp_timer_get_time(): only a private requirement of esp_wifi
                       PRIV_REQUIRES esp_timer)

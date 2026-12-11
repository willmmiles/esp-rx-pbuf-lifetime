# ESP-IDF component build. PlatformIO builds use library.json + rx_pbuf_lifetime.py instead;
# keep the two in step (sources, wrapped symbols, native Wi-Fi targets).
#
# Layer 1 (netif_rx_pbuf.c): every target.
# Layer 2 (wifi_rx_release.c): only targets with a native Wi-Fi driver (SOC_WIFI_SUPPORTED; not
# e.g. ESP32-P4, whose Wi-Fi goes through esp_wifi_remote). esp_wifi is required unconditionally:
# Kconfig values are not set during the early requirements pass, and the component exists
# (headers only) on targets without Wi-Fi.
set(srcs "src/netif_rx_pbuf.c")
set(wraps esp_pbuf_allocate esp_netif_new esp_netif_attach esp_netif_set_driver_config esp_netif_destroy)
if(CONFIG_SOC_WIFI_SUPPORTED)
    list(APPEND srcs "src/wifi_rx_release.c")
    list(APPEND wraps esp_wifi_init esp_wifi_deinit)
endif()

# WHOLE_ARCHIVE: nothing calls into this component directly; its objects must be linked so the
# __wrap_* definitions exist whatever the archive order.
idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_netif lwip esp_wifi
                       WHOLE_ARCHIVE)

foreach(sym IN LISTS wraps)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${sym}")
endforeach()

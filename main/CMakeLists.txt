idf_component_register(SRCS "app_main.c" "launcher_pin.c" "boot_animation.c" "portal.c" "app_library.c" "app_image_storage.c" "direct_store.c"
                       EMBED_TXTFILES "portal.html" "portal_cert.pem" "portal_key.pem"
                       INCLUDE_DIRS "."
                       REQUIRES esp_wifi esp_event esp_netif esp_wifi_remote esp_https_server app_update nvs_flash mbedtls driver pmic_axp2101 ksdiy_p4c5_bsp lvgl osptek_core fatfs sdmmc bootloader_support esp_partition esp_timer)
# Match KSDIY board-test remote Wi-Fi buffer defaults for ESP-IDF 5.5.
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    CONFIG_WIFI_RMT_STATIC_RX_BUFFER_NUM=10
    CONFIG_WIFI_RMT_DYNAMIC_RX_BUFFER_NUM=32
    CONFIG_WIFI_RMT_TX_BUFFER_TYPE=1
    CONFIG_WIFI_RMT_DYNAMIC_TX_BUFFER_NUM=32
    CONFIG_WIFI_RMT_DYNAMIC_RX_MGMT_BUF=0
    CONFIG_WIFI_RMT_ESPNOW_MAX_ENCRYPT_NUM=7)

idf_component_register(SRCS "hooks.c" "../../components/osptek_core/osptek_handoff.c"
    INCLUDE_DIRS "../../components/osptek_core/include"
    REQUIRES bootloader_support esp_app_format spi_flash esp_rom hal)

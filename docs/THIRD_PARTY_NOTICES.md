# BSVV Launcher third-party notices

BSVV Launcher is an independent project for the KSDIY ESP32-P4/C5 board. The following projects are used by the firmware or provide direct functional/design references. Preserve each project's own license and notice files when redistributing its source or a firmware bundle.

| Project | Use/reference | License | License source |
|---|---|---|---|
| ESP-IDF 5.5.5 | Firmware framework and runtime | Apache-2.0 | `tools/esp-idf-v5.5.5/LICENSE` |
| LVGL 9 | Touch UI widgets and rendering | MIT | [Upstream license](https://github.com/lvgl/lvgl/blob/master/LICENCE.txt); no license file was present in the local managed-component copy |
| KSDIY P4/C5 BSP | Panel, touch, and board initialization | Apache-2.0 | `managed_components/kevincoooool__ksdiy_p4c5_bsp/LICENSE` |
| ESP LCD ST7102 | Display driver | Apache-2.0 | `managed_components/kevincoooool__esp_lcd_st7102/LICENSE` |
| ESP LCD touch and ST7123 | Touch controller support | Apache-2.0 | `managed_components/espressif__esp_lcd_touch*/license.txt` |
| ESP LVGL adapter | LVGL integration | Apache-2.0 | `managed_components/espressif__esp_lvgl_adapter/LICENSE` |
| ESP-Hosted | P4/C5 hosted transport | Apache-2.0 | `managed_components/espressif__esp_hosted/LICENSE` |
| ESP Wi-Fi Remote | Remote Wi-Fi API | Apache-2.0 | `managed_components/espressif__esp_wifi_remote/LICENSE` |
| AXP2101 PMIC component | Board power-management support | Apache-2.0 | `managed_components/kevincoooool__pmic_axp2101/LICENSE` |
| bmorcelli/Launcher | Functional/product inspiration only; no source is copied | MIT | [Upstream license](https://github.com/bmorcelli/Launcher/blob/main/LICENSE) |

Other managed Espressif components retain their own license files in their respective component directories. The bundled `esp_ipa` and `esp_video` components use Espressif's MIT license. Review each component's notices against the selected dependency lockfile when making a release.

The BSVV Launcher application source is maintained by 9W3SPY / BSVV TEAM. No separate redistribution license has been declared for the original application source in this project yet.

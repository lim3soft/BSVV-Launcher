# KSDIY ESP32-P4C5 app developer reference

Use this reference for the **4.3-inch KSDIY ESP32-P4C5 development board marked GitHub: kevincoooool, 20260827**. These settings describe the board used with BSVV Launcher. Recheck the pinout before using a different PCB revision or carrier.

## Hardware and release baseline

| Item | Board or build value |
| --- | --- |
| Application processor | ESP32-P4 silicon rev **v3.2**, 400 MHz. The launcher image declares P4 rev **v3.1 through v3.99**. |
| eFuse block | **v1.2** reported by hardware. The v0.1.6 and v0.1.7 app descriptors declare compatibility through eFuse block v1.99. |
| Wireless processor | **ESP32-C5** over four-bit SDIO. The serial log identifies `esp32c5` and reports an active ESP-Hosted transport. |
| P4 flash | **16 MiB**, QIO at **80 MHz** in the running firmware. The ESP image boots in DIO first, then the second-stage bootloader enables QIO. |
| P4 PSRAM | **32 MiB**, hex SPI at **80 MHz**. The launcher copies executable code and read-only data to PSRAM at startup. |
| Screen | **ST7102**, 4.3-inch **480 × 800 portrait**. RGB565, two MIPI DSI lanes at 820 Mbps per lane in the pinned BSP. |
| Touch | **ST7123**. The board reported touch firmware **1.71.1.5** and a 480 × 800 touch area. |
| Power and battery | **AXP2101** on I²C. The log identifies the PMIC and its interrupt on GPIO21. |
| Launcher releases | **v0.1.8** is the recovery build for the repeated settings snapshot issue reported on **v0.1.6**. The v0.1.8 build awaits confirmation on the board. The owner confirmed the **v0.1.7** app-only test upgraded through the device portal. The test build adds an About message and increments the version. |
| App launch observation | The owner successfully installed and booted an extracted BSVV user app payload. More apps and longer saved-data tests remain to be checked. |

The version of the **firmware already on the C5** is unrecorded. The ESP-Hosted version below is the library compiled for the **P4 host**. Keep the working C5 image during ordinary app development. The [KSDIY hardware guide](https://ksdiy.top/tutorials/idf-esp32p4-c5%E5%BC%80%E5%8F%91%E6%9D%BF%E4%BB%8B%E7%BB%8D) and [vendor C5 flasher notes](https://components.espressif.com/components/kevincoooool/ksdiy_c5_sdio_flasher/versions/1.1.0/readme) give the hardware background.

## Wiring used by the launcher

| Interface | Pins and settings | Integration note |
| --- | --- | --- |
| LCD reset and PHY | GPIO22 resets the panel and touch together. The DSI PHY uses internal LDO 3 at 2.5 V. | Use the BSP's P4 v3.x clock selection. |
| Backlight | GPIO6, active high, LEDC at 10 kHz. | Keep it off until the LVGL render task completes the first frame. |
| Shared I²C bus | I²C0, SDA GPIO7, SCL GPIO8, 400 kHz. Touch IRQ GPIO23. | Reuse the BSP's I²C bus for touch and PMIC. The touch driver uses reset GPIO `-1` because it shares GPIO22 with the panel. |
| PMIC | AXP2101 at I²C address `0x34`, IRQ GPIO21. | Use the PMIC driver for battery readings and board power. |
| C5 radio | SDIO **slot 1**, CLK 18, CMD 19, D0–D3 14–17, reset control GPIO54, 40 MHz. | Keep this slot dedicated to ESP-Hosted. Use the pinned reset configuration. |
| microSD / TF | SDMMC **slot 0**, CLK 43, CMD 44, D0–D3 39–42, internal LDO 4 in the mount code. | Use a FAT32 card. `SDMMC_HOST_DEFAULT()` selects slot 1, so explicitly set `host.slot = SDMMC_HOST_SLOT_0`. The launcher skips a failed mount and keeps running. |
| GPIO keys | GPIO35 and GPIO0, active low. | The launcher uses them to navigate. GPIO35 is also the P4 BOOT control during reset. |
| Serial console | UART0 TX GPIO37, RX GPIO38, **115200 baud**. | Use the board's USB-TTL Type-C port with the CH343P bridge for logs. The other debug connector uses native P4 USB. |

The microSD pinout and driver setup come from the launcher source and board guide. The captured boot log shows a card probe timeout, so a successful card mount still needs a separate check. For audio, camera, RS485 and other peripherals, start with the vendor guide for your PCB revision and confirm pin use before enabling those drivers.

## Pinned SDK and drivers

These are the versions resolved in [dependencies.lock](../dependencies.lock). Use them as a starting point for a new app.

| Purpose | Component or tool | Version |
| --- | --- | --- |
| SDK | ESP-IDF | **5.5.5** |
| RISC-V compiler | Espressif GCC toolchain | **esp-14.2.0_20260121** |
| Board setup | `kevincoooool/ksdiy_p4c5_bsp` | **1.3.2** |
| Display panel | `kevincoooool/esp_lcd_st7102` | **1.0.4** |
| Touch controller | `espressif/esp_lcd_touch_st7123` | **1.0.2** |
| Touch abstraction | `espressif/esp_lcd_touch` | **1.2.1** |
| PMIC | `kevincoooool/pmic_axp2101` | **1.1.2** |
| UI | `lvgl/lvgl` | **9.5.0** |
| Display and input tasks | `espressif/esp_lvgl_adapter` | **0.5.3** |
| Wi-Fi host transport | `espressif/esp_hosted` | **2.12.9** |
| Remote Wi-Fi API | `espressif/esp_wifi_remote` | **1.6.1** |
| microSD, FATFS and UART | ESP-IDF drivers | Included in **5.5.5** |

For exact direct pins see [main/idf_component.yml](../main/idf_component.yml). BSP 1.3.2 fixes the old DSI PHY clock choice on P4 v3.x. Keep the v3 silicon profile and BSP together when starting a new project. [KSDIY BSP 1.3.2 release documentation](https://components.espressif.com/components/kevincoooool/ksdiy_p4c5_bsp/versions/1.3.2/readme?language=en)

## Flash allocation and app data

This is the **launcher partition layout** from [partitions.csv](../partitions.csv) and the board's boot log. The second-stage bootloader starts at `0x2000`, and the partition table starts at `0x10000`.

| Partition | Offset | Size | Use |
| --- | ---: | ---: | --- |
| `nvs` | `0x11000` | 16 KiB | Default NVS for the currently running app |
| `otadata` | `0x15000` | 8 KiB | OTA metadata area |
| `phy_init` | `0x17000` | 4 KiB | PHY data area reserved by the layout |
| `model` | `0x20000` | 3 MiB | SPIFFS data area reserved by the layout |
| `storage` | `0x320000` | 100 KiB | SPIFFS data area reserved by the layout |
| `factory` | `0x340000` | **2 MiB** | Resident launcher |
| `ota_0` | `0x540000` | **4 MiB** | Execution slot for the selected app and trial launcher updates |
| `appvault` | `0x940000` | **6.6875 MiB raw** | Internal FAT app library with wear levelling, mounted at `/flash` |
| `osp_meta` | `0xFF0000` | 64 KiB | Launcher-owned NVS for app ownership, auto boot and other metadata |

- Install application binaries into the launcher library. It stores them in `/flash/apps` or `/sdcard/apps`, stages the selected image in `ota_0`, and arms a single-use RTC launch ticket. A reset returns to the resident launcher. If a default app is configured, the launcher shows its cancellable auto-boot countdown after reset.
- **4 MiB** is the maximum installed app image size. **2 MiB** is the maximum launcher update size. The v0.1.6 launcher is **1,927,936 bytes**, leaving **169,216 bytes** in its factory partition. The confirmed v0.1.7 test image is **1,928,112 bytes**. Actual appvault space is smaller than its raw allocation because FAT and wear levelling reserve space.
- Use ESP-IDF's default **`nvs`** for small app settings. The launcher snapshots and restores that partition per app. Custom partitions, raw flash writes, and shared files outside the app data directories are outside that isolation. Keep `appvault` and `osp_meta` under launcher control.
- Check any named partition or filesystem that your app expects. The supplied full BSVV firmware bundles use their own layout, including a `c5_fw` entry. If you port a stand-alone firmware, account for its partition dependencies before using its app-only image with this launcher.

## RAM and stack allocation

| Allocation | Current configuration or measured value |
| --- | --- |
| Physical PSRAM | **32 MiB** at 80 MHz |
| PSRAM general heap at startup | The captured v0.1.5 XIP boot added a **30,976 KiB** main PSRAM heap region plus small alignment-gap regions. This is a representative startup log before application allocations. |
| Internal startup heap regions | The same log reported **423 KiB** retention RAM and **18 KiB** in another RAM region, plus separate RTC and SPM regions. Check allocator capabilities before treating these as one pool. |
| Internal DMA reserve | **32 KiB** reserved for DMA/internal allocations by the PSRAM integration. |
| Default allocation preference | `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=16384` sets the allocator's internal/PSRAM preference threshold. Wi-Fi/lwIP can use PSRAM where supported. |
| LCD frame buffers | **768,000 bytes** per RGB565 frame. The pinned adapter's default MIPI triple-buffer mode allocates **2,304,000 bytes** for three full frame buffers, before draw buffers and overhead. |
| Main stack | **6 KiB** in v0.1.6 and the v0.1.7 upgrade build. |
| LVGL heap (launcher v0.4.8) | Use `CONFIG_LV_USE_CLIB_MALLOC=y` with `CONFIG_SPIRAM_USE_MALLOC=y`. The previous 64 KiB pool could fail a 3,888-byte draw mask allocation when returning from Manage Apps. |
| LVGL render stack | **40 KiB** in internal RAM, configured by the pinned BSP. |
| Launcher app actions and HTTPS | **10 KiB** app actions stack and **16 KiB** HTTPS task stack. Portal uploads reuse a **4 KiB** receive buffer outside the task stack. |
| Image validation | The launcher can allocate an image-sized buffer in PSRAM to validate uploads. Allow for up to **4 MiB** temporarily during that operation. |

Use heap allocation for large images, fonts, buffers and scratch space. Use the driver's required memory capabilities for DMA. Measure free space and the largest free block with `heap_caps_get_free_size()` and `heap_caps_get_largest_free_block()` for the relevant capabilities. Measure task headroom with `uxTaskGetStackHighWaterMark()`. Leave startup rendering to the LVGL adapter and use the BSP lock around widget access from other tasks. A synchronous full first render overflowed the main stack in v0.1.5.

## Start a new ESP-IDF app

1. Use ESP-IDF **5.5.5** and set the target to **`esp32p4`** in the new project. Use [sdkconfig.defaults](../sdkconfig.defaults) and the resolved [sdkconfig](../sdkconfig) as references. Keep the new app's feature list and partition assumptions explicit.
2. For this board, set `CONFIG_ESP32P4_REV_MIN_301=y`, the **400 MHz** CPU option, **16 MiB** flash, and hex PSRAM at **80 MHz**. For display projects, match the KSDIY BSP's **RGB565** mode to LVGL's **16-bit** color depth. Keep PSRAM XIP if the app needs to render while writing P4 flash and measure the result on hardware.
3. If you use Wi-Fi, select `CONFIG_SLAVE_IDF_TARGET_ESP32C5=y` in Wi-Fi Remote. Confirm the resolved `CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5=y`, SDIO slot 1, pin set and reset GPIO. A C6 selection causes the host to reject the C5 handshake.
4. Build and take **`build/<project>.bin`**, the app image containing the ESP-IDF app descriptor. The portal accepts app-only binaries. A merged image can start with a valid ESP image header belonging to its bootloader. For offline checks use [verify_esp_app.py](../scripts/verify_esp_app.py).
5. In BSVV Launcher, enable the portal, install the app and select **Boot**. Capture the app's boot and reset logs at **115200 baud**. Check app-specific peripherals and storage, then relaunch and check that settings are restored. For launcher firmware upgrades use the separate **Update BSVV Launcher** section and a newer launcher version.

This example assumes ESP-IDF v5.5.5 at `$HOME/esp/esp-idf`. Activate it with `. $HOME/esp/esp-idf/export.sh`, then use `idf.py -B build build` in the new project. See [launcher architecture](launcher-architecture.md) for implementation details.

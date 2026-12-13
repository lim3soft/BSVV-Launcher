# BSVV Launcher v0.4.8

A touchscreen app launcher for the KSDIY ESP32-P4 v3.2 with ESP32-C5, 16 MiB flash and 32 MiB PSRAM.

Install apps through the HTTPS portal, browse them on the 480 × 800 Home screen, and set a default app with a five-second countdown. The launcher also supports a PIN lock and per-app storage checkpoints for compatible apps.

Internal apps boot in place. The empty app pool provides 13.3125 MiB. TF card apps need enough contiguous internal space to stage their executable. See the [storage and migration guide](docs/direct-install-upgrade.md) for details.

## Downloads

[**Full 16 MB image**](https://github.com/lim3soft/BSVV-Launcher/releases/download/v0.4.8/BSVV_Launcher_P4C5_v3.2_v0.4.8_Full_16MB.bin) · [**Launcher patch**](https://github.com/lim3soft/BSVV-Launcher/releases/download/v0.4.8/BSVV_Launcher_P4C5_v3.2_v0.4.8_Patch_APP.bin) · [Release notes and checksums](https://github.com/lim3soft/BSVV-Launcher/releases/tag/v0.4.8)

| Choose one | Installation |
| --- | --- |
| Fresh board | Flash **Full** at `0x0`. **Erases internal apps and settings.** |
| Existing v0.4.x expanded launcher | Use **Patch** in **Update BSVV Launcher** or flash it at `0x20000` with full erase off. |

Public images share a release-only Wi-Fi password and certificate key. Read the password on the Portal screen after upgrading. Use the portal in a trusted setting or build locally for unique credentials.

## Screenshots

Saved 480 × 800 LVGL previews from the v0.4 series. App names, connection details and version labels are examples.

| Home | Manage Apps | Boot progress |
|:---:|:---:|:---:|
| ![Home](docs/screenshots/02-app-grid.png) | ![Manage Apps](docs/screenshots/11-manage-bottom.png) | ![Boot progress](docs/screenshots/06-booting-app.png) |

| PIN unlock | PIN settings | Change PIN |
|:---:|:---:|:---:|
| ![PIN unlock](docs/screenshots/01-pin-unlock.png) | ![PIN settings](docs/screenshots/04-pin-settings.png) | ![Change PIN](docs/screenshots/05-change-pin.png) |

| More apps | Web portal | About |
|:---:|:---:|:---:|
| ![More apps](docs/screenshots/07-home-page-two.png) | ![Web portal](docs/screenshots/09-portal-credit.png) | ![About](docs/screenshots/08-about-credit.png) |

## Build

Use ESP-IDF **v5.5.5** with ESP32-P4 tools and OpenSSL. From the repository root, activate ESP-IDF and generate the local HTTPS certificate once.

```sh
. "$HOME/esp/esp-idf/export.sh"
./scripts/setup-portal.sh
idf.py build
python3 scripts/verify_esp_app.py build/osptek_launcher_expanded.bin
```

The setup script generates a local Wi-Fi password in `main/portal_password.h`. To retain your existing password, edit this ignored header before building. The Portal screen shows the configured password.

The checked-in sdkconfig targets ESP32-P4. Keep the generated PEM files private. The resulting firmware contains the portal key, so use a separate certificate for each deployment.

## Install

For an existing v0.4.x expanded installation, upload `build/osptek_launcher_expanded.bin` through **Update BSVV Launcher**. USB updates of this app image use **0x20000** with full-chip erase disabled.

For a fresh board, run `idf.py -p PORT flash monitor` with the actual serial port. Back up existing data before changing layouts. A fresh flash replaces the bootloader and partition table.

## Manage Apps fix

Version 0.4.8 uses the PSRAM-capable system heap for LVGL. The previous 64 KiB pool could exhaust while rendering Home. Desktop tests passed 200 return cycles. Physical board confirmation is pending.

[Hardware reference](docs/ksdiy-p4c5-developer-reference.md) · [Third-party notices](docs/THIRD_PARTY_NOTICES.md)

Developed by 9W2RAR (previously 9W3SPY) · BSVV Team

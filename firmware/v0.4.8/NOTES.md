For KSDIY ESP32-P4 v3.2 / ESP32-C5 with 16 MiB flash. This build changes LVGL memory allocation to address the freeze when returning Home from Manage Apps.

**Download one BIN.**

* **Full 16MB** — fresh install at `0x0`. Replaces flash contents, including installed apps and settings. Back up your data first.
* **Patch APP** — existing v0.4.x expanded layout only. Use **Update BSVV Launcher** in the portal or flash at `0x20000` with full erase disabled. This is a complete launcher app image. Do not install it as a user app.

[USB web flasher](https://esp32.nightfall.monster) · [Source and build instructions](https://github.com/lim3soft/BSVV-Launcher/tree/v0.4.8)

The public images share a release-only Wi-Fi password and self-signed TLS key. Treat both as public. Read the password on the Portal screen and reconnect after updating. Enable the portal only in a trusted setting. For unique credentials, build locally.

Checksums are provided in SHA256SUMS. Desktop-tested. These release images have not been tested on a physical board.

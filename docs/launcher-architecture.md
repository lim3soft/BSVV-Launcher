# BSVV Launcher architecture

## Target profile

Use the [KSDIY ESP32-P4C5 app developer reference](ksdiy-p4c5-developer-reference.md) for the confirmed board revision, current pinout, component versions and RAM budget. The P4 runs the UI and apps. The C5 supplies Wi-Fi over ESP-Hosted.

## Runtime model

1. Keep BSVV Launcher in the factory partition. The custom P4 bootloader runs a selected app only for a valid one-use RTC ticket; normal power-on and app reset return to the launcher.
2. Keep app packages as ordinary files in `/flash/apps` or `/sdcard/apps`. The FAT library size is determined by available storage; the number of records is no longer fixed in the UI/API.
3. On boot, use the copy already in `ota_0` when its bytes match the selected package. Otherwise copy the package to `ota_0` and let ESP-IDF validate it. The SD card is storage, not an executable partition source.
4. The `ota_0` partition is 4 MiB, so every bootable image must fit that slot. Library capacity can be larger than the execution limit.
5. Uploads use a 4 KiB receive buffer outside the HTTPS task stack and a `.part` file. The file is checked before its final rename. A failed transfer or invalid image is removed without appearing as an installed app. Browser multi-select uploads files sequentially and reports each result.

The current 16 MiB partition table places the factory launcher at `0x340000` (2 MiB), the app execution slot at `0x540000` (4 MiB), flash app vault at `0x940000` (6.7 MiB), and launcher metadata NVS at `0xFF0000` (64 KiB). The existing 16 KiB default `nvs` partition is reserved for the running app's ordinary NVS state.

## Per-app data

The launcher stores one raw image of the default `nvs` partition per app, in that app's library location under `.userdata/`. Before launching an app it restores that app's NVS image, or erases the default NVS partition for a first launch. Before using launcher services after reset, it reads the persistent owner marker from `osp_meta`, snapshots the app's current default NVS image, and clears the marker only after the snapshot is safely renamed into place. If the storage containing the previous app is missing or the snapshot fails, launching another app is blocked so its NVS state is not silently replaced.

This isolates firmware that uses the normal ESP-IDF default NVS partition. It does not isolate an image that writes raw flash addresses, custom NVS partitions, or other fixed-address data regions. Those packages need an explicit manifest and compatible data layout. NVS files are plain library files; flash-encryption deployments need a separate encrypted snapshot design before using this mechanism.

## UI direction

The embedded library uses four visible rows per page, storage badges, and explicit Boot, Manage app, Web Portal, and About actions. Manage app provides uninstall and auto boot. Touch selects and activates on-screen controls; GPIO35 and GPIO0 cycle through installed apps. The browser portal provides multi-file selection, sequential progress, destination selection, and a paged catalog. Keep error states visible and do not auto-boot an image immediately after upload.

## Remaining engineering work

- The reported hardware checks include a successful update from the portal and one installed BSVV app boot. Check additional apps and confirm microSD mounting with a known FAT32 card.
- Test NVS capture/restore with two separate sample apps, including reset, power removal, unavailable SD, and interrupted upload cases.
- Define package metadata for display name, stable app ID, version, and non-default data partitions.
- Confirm flash-encryption behavior before enabling encrypted deployments.
- Provide a partition-table migration and backup path for boards already running another firmware layout.

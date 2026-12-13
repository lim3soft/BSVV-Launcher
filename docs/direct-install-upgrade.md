# BSVV Launcher v0.4.0 for KSDIY ESP32-P4 v3.2 / ESP32-C5

This release installs internal apps directly into the flash regions they boot from. It keeps the touchscreen and web portal screens, browser BIN extraction, install, update, uninstall, auto boot and SD workflows. A selected internal app is checked in place and launched through a one-use RTC handoff. The bootloader exposes the selected app as OTA 0 and restores the factory table on return.

The empty internal app pool is **13.3125 MiB** before allocation overhead. Internal apps can use the available contiguous space in the pool. The pool supports 16 internal apps and shares free space with temporary SD and launcher-update images. An SD app needs a contiguous internal flash region for its executable copy. Repeated use can reuse that copy. App updates require room to write the replacement while the previous version is still usable. Total free bytes may exceed the largest available contiguous extent.

## Expanded layout in v0.4.0

The 2 MiB factory partition starts at `0x20000`. The app pool spans `0x220000` through `0xF6FFFF`. The legacy `model` and `storage` partitions are reclaimed. Apps that depended on those partitions need a build that reads their assets elsewhere.

For a fresh install, flash the full 16 MiB BIN at `0x0`. This resets onboard apps and settings. For an existing v0.3.0–0.3.5 direct library, back up flash and use the USB migration patch. The patch writes individual regions and preserves the app index, existing app extents, NVS, settings vault and launcher metadata. The previous extents stay at their original locations, so the added free region may be separate from other free space. See `PATCH_README.txt` inside the package for exact offsets. The initial v0.4.0 transition uses USB. Subsequent app-only updates built for the expanded layout can use the portal.

The portal writes TF uploads to a temporary file, validates the checksum and image hash, then publishes the file to the card library. TF install capacity depends on FAT32 free space and the current 2 GiB minus one byte file-position limit. Apps larger than the pool can stay on the card. The ESP32-P4 bootloader runs an image from internal flash, so a TF-installed app needs a contiguous flash region of its size to start. Insert the card and select **Refresh** if it was absent at boot.

## Prepare a new TF card

On v0.3.3 or later, insert the card, open the portal and select **Refresh**. If the card is detected but the library cannot be opened, select **Format SD card as FAT32** and confirm. Formatting erases the files and saved app data on the inserted card. After formatting and remounting, the portal selects **SD card** as the install destination.

For SD write timeouts on v0.3.4, select **Refresh** and retry the install. The TF slot uses a 1-bit bus at up to 10 MHz, and after an I/O error it remounts at up to 5 MHz for the rest of the session. The serial log reports the actual clock at mount.

## Boot from a TF library

Starting with v0.3.2, choose **SD card** in the portal to keep the original app-only or merged BIN. To use a laptop card reader, put the BIN in the card's `/apps` directory, insert the card and restart the launcher. Open **App Library**, select the file and tap **Boot**.

For a supported merged BIN, the launcher finds the factory app or the first OTA app in the package's partition table. It streams the selected executable into a reusable internal flash region. The original BIN and its saved launcher-managed settings live on the card. The launcher stages only the selected app image. Bundle any required assets separately using the paths the app expects.

A 20 MiB merged BIN can boot if its executable fits in the available contiguous region. The largest possible region is 13.3125 MiB before other allocated flash apps. A 20 MiB app-only executable can be kept on TF for storage.

## Migrate a v0.2.x library through USB

The change needs a new bootloader and partition table. Use the USB package and leave the full-chip erase option off. The web portal can apply future app-only launcher updates that use this layout.

1. Reboot into the old launcher so it can save the last app’s settings. Tap the screen to stop an active auto-boot countdown and wait for the library.
2. Open a terminal in the extracted package directory. Activate the local KSDIY toolchain and set the serial port. Close the serial monitor first.

   ```sh
   . $HOME/esp/esp-idf/export.sh
   PORT=/dev/ttyACM0
   ```

3. Back up the entire device flash. Treat the copy as private because it can include Wi-Fi credentials and other settings.

   ```sh
   python -m esptool --chip esp32p4 --port "$PORT" --after no_reset read_flash \
     0x0 0x1000000 BSVV-before-v040.bin
   ```

4. Rebuild the library from the backup. This supports the old one-slot and two-slot BSVV libraries. It validates raw or compressed app files, prepares bootable extents, and verifies the copied settings. The original backup stays intact. Stop if migration reports an error. If provisioning a fresh library, omit `--backup BSVV-before-v040.bin`.

   ```sh
   python migrate_direct_library.py prepared --backup BSVV-before-v040.bin
   ```

5. Write the files after the migration reports success. The command writes a prepared app pool when one is present. The default NVS and launcher metadata locations are preserved. Keep USB power connected until writing and verification complete.

   ```sh
   set -- 0x18000 prepared/app-index.bin 0xf70000 prepared/app-settings.bin
   if [ -f prepared/app-pool.bin ]; then
     set -- "$@" 0x220000 prepared/app-pool.bin
   fi
   python -m esptool --chip esp32p4 --port "$PORT" -b 460800 write_flash \
     --flash_mode dio --flash_freq 80m --flash_size 16MB \
     0x2000 bootloader.bin 0x10000 partition-table.bin 0x20000 launcher.bin "$@"
   ```

6. Confirm your apps are listed, then switch between QSO Vision and BSVV User. In the serial log at 115200, `Launch timing` reports each image’s flash address, verification time and settings restore time. App startup after the reboot is separate.

The bootloader can erase and rewrite one 4 KiB partition-table sector when mapping an app and again when returning to the launcher. Host tests covered interrupted table writes, but physical power-loss behavior and long-term sector wear still need board testing.

## Roll back to the previous layout

A complete backup restores the old bootloader, table, library and settings on the same device. Restoring it replaces changes made after the backup.

```sh
python -m esptool --chip esp32p4 --port "$PORT" -b 460800 write_flash \
  --flash_mode keep --flash_freq keep --flash_size keep 0x0 BSVV-before-v040.bin
```

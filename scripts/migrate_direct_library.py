#!/usr/bin/env python3
"""Prepare an expanded BSVV flash library from the current board's complete backup."""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import zlib

from migrate_flash_library import extract_vault, inventory
from verify_esp_app import verify

POOL_START = 0x220000
POOL_END = 0xF70000
SECTOR = 0x1000
ALIGNMENT = 0x10000
SETTINGS_SIZE = 0x80000
INDEX_MAGIC = 0x42534931
APP_COUNT = 16
RECORD_COUNT = 18
OLD_VAULTS = {(0x940000, 0x6B0000), (0xB40000, 0x4B0000)}
NAME_CHARS = frozenset('abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. ')


def old_vault(backup: bytes) -> bytes:
    if len(backup) != 0x1000000:
        raise ValueError('expected a complete 16 MiB flash backup')
    for pos in range(0x10000, 0x10C00, 32):
        magic, kind, subtype, address, size, label, flags = struct.unpack_from('<HBBII16sI', backup, pos)
        if magic != 0x50AA:
            break
        if label.rstrip(b'\0') == b'appvault':
            if (kind, subtype, flags) == (1, 0x81, 0) and (address, size) in OLD_VAULTS:
                return backup[address:address + size]
            break
    raise ValueError('the backup does not have a supported BSVV 0.2.x library layout')


def round_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def restore_image(data: bytes) -> bytes:
    if not data.startswith(b'BSVZ'):
        return data
    size = struct.unpack_from('<I', data, 4)[0]
    if not 288 <= size <= 0x400000:
        raise ValueError('invalid compressed image size')
    stream = zlib.decompressobj()
    raw = stream.decompress(data[8:], size + 1)
    if len(raw) != size or not stream.eof or stream.unused_data:
        raise ValueError('incomplete or invalid compressed image')
    return raw


def valid_name(name: str) -> bool:
    return 5 <= len(name) <= 55 and name[0] != ' ' and name.lower().endswith('.bin') and all(
        char in NAME_CHARS for char in name)


def index_image(records: list[tuple[str, int, bytes]]) -> bytes:
    index = bytearray(struct.pack('<II', INDEX_MAGIC, 0))
    for name, address, image in records:
        index.extend(struct.pack('<56sII32s', name.encode('ascii'), address, len(image),
                                 hashlib.sha256(image).digest()))
    index.extend(bytes((RECORD_COUNT - len(records)) * 96))
    checksum = 2166136261
    for byte in index:
        checksum = ((checksum ^ byte) * 16777619) & 0xFFFFFFFF
    index.extend(struct.pack('<I', checksum))
    # Erase the other catalog bank and the launcher recovery marker.
    return bytes(index).ljust(SECTOR * 3, b'\xff')


def settings_image(source: Path, work: Path) -> bytes:
    from wl_fatfsgen import WLFATFS

    vault = WLFATFS(size=SETTINGS_SIZE, sector_size=SECTOR, long_names_enabled=True)
    vault.plain_fatfs.generate(str(source))
    vault.init_wl()
    image = bytes(vault.fatfs_binary_image)
    if len(image) != SETTINGS_SIZE:
        raise ValueError('unexpected size of the rebuilt settings partition')
    destination = work / 'verify'
    extract_vault(image, destination)
    if inventory(source) != inventory(destination):
        raise ValueError('a saved settings file failed readback verification')
    return image


def stage(backup: bytes | None, output: Path) -> None:
    with tempfile.TemporaryDirectory(prefix='bsvv-direct-') as directory:
        work = Path(directory)
        settings = work / 'settings'
        new_data = settings / 'apps' / '.userdata'
        new_data.mkdir(parents=True)
        records = []
        pool = bytearray()
        if backup is not None:
            old = work / 'old'
            extract_vault(old_vault(backup), old)
            apps = next((path for path in old.iterdir() if path.is_dir() and path.name.lower() == 'apps'), None)
            if apps is None:
                raise ValueError('could not read the old app directory')
            names = set()
            checked_image = work / 'check.bin'
            for app in sorted(apps.iterdir(), key=lambda path: path.name.lower()):
                if not app.is_file() or not app.name.lower().endswith('.bin'):
                    continue
                name = app.name
                if not valid_name(name) or name.lower() in names:
                    raise ValueError(f'invalid or duplicate app name: {name}')
                if len(records) == APP_COUNT:
                    raise ValueError(f'the direct library supports {APP_COUNT} internal apps')
                image = restore_image(app.read_bytes())
                checked_image.write_bytes(image)
                verify(checked_image)
                offset = round_up(len(pool), ALIGNMENT)
                end = offset + round_up(len(image), SECTOR)
                if end > POOL_END - POOL_START:
                    raise ValueError('the expanded apps do not fit in the direct flash pool')
                pool.extend(b'\xff' * (offset - len(pool)))
                pool.extend(image)
                pool.extend(b'\xff' * (end - len(pool)))
                records.append((name, POOL_START + offset, image))
                names.add(name.lower())
            previous_data = next((path for path in apps.iterdir()
                                  if path.is_dir() and path.name.lower() == '.userdata'), None)
            if previous_data is not None:
                for file in previous_data.iterdir():
                    if file.is_file() and file.name.lower().endswith(('.nvs', '.nvs.bak')):
                        shutil.copyfile(file, new_data / file.name)
        files = {'app-index.bin': index_image(records), 'app-settings.bin': settings_image(settings, work)}
        if pool:
            files['app-pool.bin'] = pool
        output.mkdir()
        for name, payload in files.items():
            with (output / name).open('xb') as file:
                file.write(payload)
        print(f'Prepared and verified {len(records)} app image(s) and saved settings in {output}')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='new directory for the migration payloads')
    parser.add_argument('--backup', type=Path, help='complete board backup from BSVV 0.2.x')
    args = parser.parse_args()
    fatfs = Path(os.environ.get('IDF_PATH', '')) / 'components' / 'fatfs'
    if not (fatfs / 'wl_fatfsgen.py').is_file():
        parser.error('activate the local ESP-IDF v5.5.5 environment first')
    sys.path.insert(0, str(fatfs))
    try:
        stage(args.backup.read_bytes() if args.backup else None, args.output)
    except Exception as error:
        print(f'Migration stopped: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())

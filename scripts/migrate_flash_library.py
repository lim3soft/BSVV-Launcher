#!/usr/bin/env python3
"""Rebuild the BSVV Launcher v0.2.4 flash library for the v0.2.5 partition map."""

import argparse
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile
from types import SimpleNamespace

FLASH_SIZE = 0x1000000
PARTITION_TABLE = 0x10000
OLD_VAULT_OFFSET = 0x940000
OLD_VAULT_SIZE = 0x6B0000
NEW_VAULT_SIZE = 0x4B0000
SECTOR_SIZE = 4096


def verify_old_layout(flash: bytes) -> None:
    if len(flash) != FLASH_SIZE:
        raise ValueError('expected a complete 16 MiB flash backup')
    for entry in range(PARTITION_TABLE, PARTITION_TABLE + 0xC00, 32):
        magic, kind, subtype, offset, size, raw_label, flags = struct.unpack_from('<HBBII16sI', flash, entry)
        if magic != 0x50AA:
            break
        if raw_label.rstrip(b'\0') == b'appvault':
            if (kind, subtype, offset, size, flags) == (1, 0x81, OLD_VAULT_OFFSET, OLD_VAULT_SIZE, 0):
                return
            break
    raise ValueError('the backup does not contain the original single-slot app library')


def extract_vault(image: bytes, destination: Path) -> None:
    import fatfsparse
    from fatfs_utils.boot_sector import BootSector
    from fatfs_utils.fat import FAT
    from wl_fatfsgen import remove_wl

    plain = remove_wl(image)
    if plain[510:512] != b'\x55\xaa':
        raise ValueError('could not find the boot sector in the wear-levelled app library')
    boot = BootSector()
    boot.parse_boot_sector(plain)
    state = boot.boot_sector_state
    if state.sector_size != SECTOR_SIZE or state.size != len(plain):
        raise ValueError('unexpected app library filesystem geometry')
    directory_start = state.root_directory_start
    directory_end = directory_start + state.root_dir_sectors_cnt * state.sector_size
    fatfsparse.args = SimpleNamespace(long_name_support=True)
    fat = FAT(state, init_=False)
    fatfsparse.traverse_folder_tree(plain[directory_start:directory_end], str(destination), state, fat, plain)


def inventory(root: Path) -> dict:
    files = {}
    for path in root.rglob('*'):
        name = path.relative_to(root).as_posix().casefold()
        if name in files:
            raise ValueError(f'duplicate FAT path: {name}')
        files[name] = None if path.is_dir() else hashlib.sha256(path.read_bytes()).digest()
    return files


def migrate(flash: bytes) -> bytes:
    from wl_fatfsgen import WLFATFS

    verify_old_layout(flash)
    with tempfile.TemporaryDirectory(prefix='bsvv-vault-') as tmp:
        root = Path(tmp)
        source = root / 'source'
        extract_vault(flash[OLD_VAULT_OFFSET:OLD_VAULT_OFFSET + OLD_VAULT_SIZE], source)
        if not any(child.is_dir() and child.name.lower() == 'apps' for child in source.iterdir()):
            raise ValueError('the original app library folder could not be extracted')
        target = WLFATFS(size=NEW_VAULT_SIZE, sector_size=SECTOR_SIZE, long_names_enabled=True)
        target.plain_fatfs.generate(str(source))
        target.init_wl()
        image = bytes(target.fatfs_binary_image)
        if len(image) != NEW_VAULT_SIZE:
            raise ValueError('generated library has the wrong size')
        verify = root / 'verify'
        extract_vault(image, verify)
        if inventory(source) != inventory(verify):
            raise ValueError('file names or contents changed when rebuilding the library')
        return image


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('backup', type=Path, help='complete ESP32-P4 flash backup from esptool read_flash')
    parser.add_argument('output', type=Path, help='new vault image to flash at 0xB40000')
    args = parser.parse_args()
    idf_path = Path(os.environ.get('IDF_PATH', ''))
    fatfs_path = idf_path / 'components' / 'fatfs'
    if not (fatfs_path / 'wl_fatfsgen.py').is_file():
        parser.error('activate the local ESP-IDF v5.5.5 environment first')
    if args.output.exists():
        parser.error('the output path must not already exist')
    sys.path.insert(0, str(fatfs_path))
    try:
        if args.backup.stat().st_size != FLASH_SIZE:
            raise ValueError('expected a complete 16 MiB flash backup')
        image = migrate(args.backup.read_bytes())
        with args.output.open('xb') as file:
            file.write(image)
    except Exception as error:
        print(f'Migration stopped: {error}', file=sys.stderr)
        return 1
    print(f'Verified migrated library: {args.output} ({len(image):,} bytes)')
    return 0


if __name__ == '__main__':
    sys.exit(main())

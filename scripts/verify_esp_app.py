#!/usr/bin/env python3
"""Offline structural verifier for an ESP32-P4 OTA application image."""
import argparse
import hashlib
import struct
import sys
from pathlib import Path

MAGIC = 0xE9
ESP32P4_CHIP_ID = 0x0012
APP_DESC_MAGIC = 0xABCD5432
APP_DESC_SIZE = 256
OTA_LIMIT = 4 * 1024 * 1024


def verify(path: Path) -> dict:
    image = path.read_bytes()
    if len(image) > OTA_LIMIT:
        raise ValueError(f"image is {len(image)} bytes; OTA slot limit is {OTA_LIMIT}")
    if len(image) < 24 or image[0] != MAGIC:
        raise ValueError("missing ESP application image header")
    count = image[1]
    if not 1 <= count <= 16:
        raise ValueError(f"invalid segment count: {count}")
    chip_id = struct.unpack_from("<H", image, 12)[0]
    if chip_id != ESP32P4_CHIP_ID:
        raise ValueError(f"image chip ID is 0x{chip_id:04x}, expected ESP32-P4 (0x0012)")

    if (
        len(image) < 32 + APP_DESC_SIZE
        or struct.unpack_from("<I", image, 28)[0] < APP_DESC_SIZE
        or struct.unpack_from("<I", image, 32)[0] != APP_DESC_MAGIC
    ):
        raise ValueError("missing app descriptor; select an app-only image, not a bootloader or flash bundle")

    pos = 24
    checksum = 0xEF
    segments = []
    for i in range(count):
        if pos + 8 > len(image):
            raise ValueError(f"segment {i + 1} header is truncated")
        load_addr, size = struct.unpack_from("<II", image, pos)
        pos += 8
        if not size or pos + size > len(image):
            raise ValueError(f"segment {i + 1} data is truncated or empty")
        for byte in image[pos:pos + size]:
            checksum ^= byte
        segments.append((load_addr, size))
        pos += size

    checksum_offset = ((pos + 16) & ~15) - 1
    if checksum_offset >= len(image):
        raise ValueError("image checksum is missing")
    if image[checksum_offset] != checksum:
        raise ValueError(
            f"checksum mismatch at 0x{checksum_offset:x}: found 0x{image[checksum_offset]:02x}, expected 0x{checksum:02x}"
        )

    hash_appended = bool(image[23] & 1)
    if hash_appended:
        digest_start = checksum_offset + 1
        digest_end = digest_start + 32
        if digest_end > len(image):
            raise ValueError("appended SHA-256 digest is truncated")
        digest = hashlib.sha256(image[:digest_start]).digest()
        if digest != image[digest_start:digest_end]:
            raise ValueError("appended SHA-256 digest does not match")

    return {
        "bytes": len(image),
        "chip_id": chip_id,
        "segments": segments,
        "checksum": checksum,
        "sha256": hashlib.sha256(image).hexdigest(),
        "appended_sha256": hash_appended,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    args = parser.parse_args()
    try:
        result = verify(args.image)
    except (OSError, ValueError) as exc:
        print(f"REJECT: {exc}", file=sys.stderr)
        return 1
    print(f"VALID ESP32-P4 OTA image: {args.image}")
    print(f"Size: {result['bytes']:,} / {OTA_LIMIT:,} bytes")
    print(f"Segments: {len(result['segments'])}")
    for i, (address, size) in enumerate(result["segments"], 1):
        print(f"  {i}: load 0x{address:08x}, {size:,} bytes")
    print(f"Checksum: 0x{result['checksum']:02x} (valid)")
    print(f"Appended SHA-256: {'valid' if result['appended_sha256'] else 'not present'}")
    print(f"File SHA-256: {result['sha256']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

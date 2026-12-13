#!/usr/bin/env python3
"""Host install/boot-path simulation using the two supplied KSDIY app images."""
import hashlib
import importlib.util
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP_DIR = ROOT.parent
IDF_TEST_IMAGES = [
    ("bsvv_user_v3.2.bin", "FLASH"),
    ("bsvv_user_v3.4.bin", "TF"),
]
OTA0_SIZE = 4 * 1024 * 1024
FLASH_VAULT_SIZE = 0x6B0000

spec = importlib.util.spec_from_file_location("verify_esp_app", ROOT / "scripts/verify_esp_app.py")
verify_module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify_module)


def main() -> None:
    source = [(APP_DIR / filename, medium) for filename, medium in IDF_TEST_IMAGES]
    images = [(path, medium, verify_module.verify(path)) for path, medium in source]
    assert sum(info["bytes"] for _, medium, info in images if medium == "FLASH") < FLASH_VAULT_SIZE
    assert all(info["bytes"] <= OTA0_SIZE for _, _, info in images)

    with tempfile.TemporaryDirectory(prefix="osptek-host-") as temp:
        base = Path(temp)
        libraries = {"FLASH": base / "flash/apps", "TF": base / "tf/apps"}
        for path in libraries.values():
            path.mkdir(parents=True)

        installed = []
        for source_path, medium, info in images:
            target = libraries[medium] / source_path.name
            shutil.copyfile(source_path, target)
            assert target.stat().st_size == info["bytes"]
            assert hashlib.sha256(target.read_bytes()).hexdigest() == info["sha256"]
            installed.append((target, medium, info))

        # Select each package from its chosen storage, stream it into the fixed
        # OTA_0 execution extent, and apply the same ESP image checks again.
        exec_slot = base / "ota_0.bin"
        ticket_test = base / "test_handoff"
        subprocess.run([
            "gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
            str(ROOT / "tests/host/test_handoff.c"),
            str(ROOT / "components/osptek_core/osptek_handoff.c"),
            "-I", str(ROOT / "components/osptek_core/include"), "-o", str(ticket_test),
        ], check=True)

        for package, medium, original in installed:
            shutil.copyfile(package, exec_slot)
            staged = verify_module.verify(exec_slot)
            assert staged["sha256"] == original["sha256"]
            subprocess.run([str(ticket_test), package.name, str(staged["bytes"])], check=True)
            print(f"INSTALL {medium}: {package.name} ({staged['bytes']:,} bytes) -> simulated OTA_0 -> boot handoff PASS")

        # Corrupt the image checksum-covered segment bytes and prove the upload
        # preflight rejects it before it can enter either library.
        bad = base / "corrupt.bin"
        damaged = bytearray(source[0][0].read_bytes())
        damaged[64] ^= 1
        bad.write_bytes(damaged)
        try:
            verify_module.verify(bad)
        except ValueError:
            print("CORRUPT IMAGE: checksum preflight rejects package PASS")
        else:
            raise AssertionError("corrupted image unexpectedly passed verifier")

    print("Host install/boot simulation: PASS (firmware machine code was not executed)")


if __name__ == "__main__":
    main()

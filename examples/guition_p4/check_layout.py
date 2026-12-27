#!/usr/bin/env python3
"""Read-only checks for the stock V2.2 flash backup and the new application."""

import argparse
import hashlib
from pathlib import Path
import struct

FLASH_BYTES = 16 * 1024 * 1024
TABLE_OFFSET = 0x8000
APP_OFFSET = 0x20000
APP_BYTES = 0x700000
ESP32_P4 = 18
# Public GUITION V2.2 application descriptor, not a device identifier.
FACTORY_ELF = bytes.fromhex(
    "b296614b17d06177703ff51219778d2b77593b627cebd03199fc07ad9f42435e"
)


def check_app(data, project):
    # ESP-IDF v5.5 image header, segment headers, checksum padding and digest.
    if len(data) < 288 or len(data) > APP_BYTES or data[0] != 0xE9:
        raise ValueError("Unexpected app size or image magic")
    chip = struct.unpack_from("<H", data, 12)[0]
    minimum, maximum = struct.unpack_from("<HH", data, 15)
    if chip != ESP32_P4 or (minimum, maximum) != (100, 199):
        raise ValueError("Expected an ESP32-P4 revision 1.x image")
    if data[80:112].split(b"\0", 1)[0] != project:
        raise ValueError("Unexpected application name")
    if not 1 <= data[1] <= 16 or data[23] != 1:
        raise ValueError("Expected a segmented image with an appended SHA-256")
    offset = 24
    for _ in range(data[1]):
        if offset + 8 > len(data):
            raise ValueError("Incomplete image segment")
        offset += 8 + struct.unpack_from("<I", data, offset + 4)[0]
    end = (offset + 16) & ~15
    if end + 32 > len(data) or hashlib.sha256(data[:end]).digest() != data[end:end + 32]:
        raise ValueError("App image digest mismatch")
    return end + 32


def check_layout(backup, partition, app):
    if len(backup) != FLASH_BYTES:
        raise ValueError("Expected a 16 MiB full flash backup")
    if len(partition) != 0xC00 or backup[TABLE_OFFSET:TABLE_OFFSET + len(partition)] != partition:
        raise ValueError("The board and build have different partition tables")
    # Confirm that the factory entry still describes the partition we inspect.
    entry = struct.unpack_from("<HBBII", partition, 2 * 32)
    if entry != (0x50AA, 0, 0, APP_OFFSET, APP_BYTES):
        raise ValueError("Unexpected factory app offset or size")
    stock = backup[APP_OFFSET:APP_OFFSET + APP_BYTES]
    check_app(stock, b"esp_brookesia_demo")
    if stock[176:208] != FACTORY_ELF:
        raise ValueError("Unknown factory build. Verify the board and layout manually")
    if check_app(app, b"guition_live") != len(app):
        raise ValueError("Unexpected bytes after the new app")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backup", type=Path, help="Private, unmodified V2.2 flash backup")
    parser.add_argument("--build-dir", type=Path, default=Path(__file__).resolve().parent / "build")
    args = parser.parse_args()
    try:
        table = args.build_dir / "partition_table" / "partition-table.bin"
        check_layout(
            args.backup.read_bytes(), table.read_bytes(),
            (args.build_dir / "guition_live.bin").read_bytes(),
        )
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print("V2.2 backup and P4 v1.x application match the expected layout. No device was written.")


if __name__ == "__main__":
    main()

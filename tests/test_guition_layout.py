"""Exercise the P4 preflight with synthetic ESP-IDF images only."""

import hashlib
import struct
import unittest

from examples.guition_p4 import check_layout as layout


def image(name, *, factory=False):
    data = bytearray(288)
    data[:2] = b"\xe9\x01"
    struct.pack_into("<H", data, 12, layout.ESP32_P4)
    struct.pack_into("<HH", data, 15, 100, 199)
    data[23] = 1
    struct.pack_into("<I", data, 28, 256)
    data[80:80 + len(name)] = name
    if factory:
        data[176:208] = layout.FACTORY_ELF
    data.extend(bytes(16))  # End of segment, padded to the next 16-byte boundary.
    return data + hashlib.sha256(data).digest()


class LayoutTests(unittest.TestCase):
    def setUp(self):
        self.table = bytearray(0xC00)
        struct.pack_into("<HBBII", self.table, 64, 0x50AA, 0, 0, 0x20000, 0x700000)
        self.backup = bytearray(layout.FLASH_BYTES)
        self.backup[0x8000:0x8C00] = self.table
        stock = image(b"esp_brookesia_demo", factory=True)
        self.backup[0x20000:0x20000 + len(stock)] = stock
        self.app = image(b"guition_live")

    def check(self):
        layout.check_layout(self.backup, self.table, self.app)

    def test_matching_layout(self):
        self.check()

    def test_truncated_backup(self):
        self.backup.pop()
        with self.assertRaisesRegex(ValueError, "16 MiB"):
            self.check()

    def test_moved_partition(self):
        self.table[70] ^= 1
        with self.assertRaisesRegex(ValueError, "different partition"):
            self.check()
        self.backup[0x8000:0x8C00] = self.table
        with self.assertRaisesRegex(ValueError, "offset or size"):
            self.check()

    def test_unknown_factory_image(self):
        stock = image(b"esp_brookesia_demo")
        self.backup[0x20000:0x20000 + len(stock)] = stock
        with self.assertRaisesRegex(ValueError, "factory build"):
            self.check()

    def test_incompatible_chip(self):
        struct.pack_into("<HH", self.app, 15, 301, 399)
        with self.assertRaisesRegex(ValueError, "revision"):
            self.check()

    def test_damaged_image(self):
        self.app[-1] ^= 1
        with self.assertRaisesRegex(ValueError, "digest"):
            self.check()

    def test_trailing_data(self):
        self.app.extend(b"extra")
        with self.assertRaisesRegex(ValueError, "Unexpected bytes"):
            self.check()

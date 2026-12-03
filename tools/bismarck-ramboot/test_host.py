#!/usr/bin/env python3
"""Host-side ELF admission tests; no serial device needed."""
import struct
import unittest
from upload import validate_image


def fixture():
    elf = bytearray(512)
    elf[:7] = b'\x7fELF\x01\x02\x01'
    struct.pack_into('>HH5I6H', elf, 16, 2, 8, 1, 0x83000000, 52, 256, 0,
                     52, 32, 1, 40, 2, 0)
    struct.pack_into('>8I', elf, 52, 1, 128, 0x83000000, 0x83000000, 16, 16, 5, 4)
    struct.pack_into('>10I', elf, 296, 0, 1, 6, 0x83000000, 128, 12, 0, 0, 4, 0)
    elf[128:140] = bytes.fromhex('2402123403e0000800000000')
    return bytearray(elf[128:140] + b'\xff' * 4), elf


class Admission(unittest.TestCase):
    def test_valid(self):
        validate_image(*fixture())

    def test_mutated_code(self):
        raw, elf = fixture()
        raw[0] ^= 1
        with self.assertRaises(ValueError): validate_image(raw, elf)

    def test_mutated_gap(self):
        raw, elf = fixture()
        raw[-1] = 0
        with self.assertRaises(ValueError): validate_image(raw, elf)

    def test_wrong_entry(self):
        raw, elf = fixture()
        struct.pack_into('>I', elf, 24, 0x83c00000)
        with self.assertRaises(ValueError): validate_image(raw, elf)

    def test_huge_segment(self):
        raw, elf = fixture()
        struct.pack_into('>I', elf, 52 + 20, 0xffffffff)
        with self.assertRaises(ValueError): validate_image(raw, elf)

    def test_truncated(self):
        raw, elf = fixture()
        with self.assertRaises(ValueError): validate_image(raw, elf[:40])

    def test_table_overflow(self):
        raw, elf = fixture()
        struct.pack_into('>I', elf, 28, 0xfffffff0)
        with self.assertRaises(ValueError): validate_image(raw, elf)


if __name__ == '__main__':
    unittest.main()

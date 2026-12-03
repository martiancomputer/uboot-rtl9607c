#!/usr/bin/env python3
import lzma
import struct
import unittest
import zlib
from package import bch6, inner_image, page_with_oob, MAX_INNER


class Packaging(unittest.TestCase):
    def test_header_and_roundtrip(self):
        raw = bytes(range(256)) * 32
        a = inner_image(raw, 0)
        self.assertEqual(a, inner_image(raw, 0))
        h = struct.unpack('>7I4B32s', a[:64])
        self.assertEqual(h[0], 0x27051956)
        self.assertEqual(h[3], len(a) - 64)
        self.assertEqual(h[4:6], (0x83000000, 0x83000000))
        self.assertEqual(zlib.crc32(a[:4] + bytes(4) + a[8:64]), h[1])
        self.assertEqual(zlib.crc32(a[64:]), h[6])
        self.assertEqual(int.from_bytes(a[69:77], 'little'), len(raw))
        self.assertEqual(lzma.decompress(a[64:], format=lzma.FORMAT_ALONE), raw)

    def test_invalid_raw(self):
        for data in (b'', bytes(0x400001)):
            with self.assertRaises(ValueError): inner_image(data, 0)

    def test_invalid_metadata(self):
        for copy, chunk, count in ((2, 0, 1), (0, 1, 1), (0, 0, 103)):
            with self.assertRaises(ValueError): page_with_oob(bytes(1), copy, chunk, count)

    def test_oob_and_ecc(self):
        a = page_with_oob(b'test', 1, 0, 1)
        self.assertEqual(len(a), 2112)
        self.assertEqual(a[:4], b'test')
        self.assertEqual(a[4:2048], b'\xff' * 2044)
        self.assertEqual(a[2048:2072], struct.pack('>HHIHHIII', 65535, 65535, 0x35323130, 1, 0, 0xffffffff, 1, 2))
        for sector in range(4):
            self.assertEqual(a[2072+sector*10:2082+sector*10],
                             bch6(a[sector*512:sector*512+512], a[2048+sector*6:2054+sector*6]))


if __name__ == '__main__': unittest.main()

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Create deterministic Bismarck inner images and offline NAND candidates.

Never opens a device or writes NAND. Raw OOB files are explicitly NOT installation
instructions; their manifest remains blocked until board boot/recovery validation.
"""
import argparse
import hashlib
import json
import lzma
import os
from pathlib import Path
import struct
import zlib
from upload import validate_image

PAGE = 2048
SPARE = 64
PAGES_PER_COPY = 128
MAX_INNER = 0x33000
MAX_RAW = 0x400000
POLY = 0x3F3CC930E4F0DCB9B17D  # degree-78 BCH6 feedback polynomial, top term omitted
MASK = (1 << 78) - 1


def bch6(data, tag):
    if len(data) != 512 or len(tag) != 6:
        raise ValueError('BCH6 requires exactly 512 data + 6 tag bytes')
    state = 0
    for value in data + tag:
        for shift in range(7, -1, -1):
            feedback = (state >> 77) ^ ((value >> shift) & 1)
            state = (state << 1) & MASK
            if feedback:
                state ^= POLY
    return (state << 2).to_bytes(10, 'big')


def page_with_oob(data, index, chunk, count):
    if len(data) > PAGE or index not in (0, 1) or not 0 <= chunk < count <= MAX_INNER // PAGE:
        raise ValueError('invalid NAND page metadata')
    data = data.ljust(PAGE, b'\xff')
    tag = struct.pack('>HHIHHIII', 0xffff, 0xffff, 0x35323130,
                      index, chunk, 0xffffffff, count, 2)
    ecc = b''.join(bch6(data[i * 512:(i + 1) * 512], tag[i * 6:(i + 1) * 6])
                   for i in range(4))
    return data + tag + ecc


def check_reference(raw):
    """Require matching real stock BCH6/OOB fixtures before emitting outer format."""
    if len(raw) != 0x100000 // PAGE * (PAGE + SPARE):
        raise ValueError('expected archived 1 MiB boot partition with 64-byte OOB')
    checked = 0
    for copy, start in ((0, 128), (1, 256)):
        first = raw[start * (PAGE + SPARE):(start + 1) * (PAGE + SPARE)]
        count = struct.unpack_from('>I', first, PAGE + 16)[0]
        if not 0 < count <= MAX_INNER // PAGE:
            raise ValueError('stock OOB count outside verified budget')
        for chunk in range(count):
            off = (start + chunk) * (PAGE + SPARE)
            page = raw[off:off + PAGE + SPARE]
            if page_with_oob(page[:PAGE], copy, chunk, count) != page:
                raise ValueError(f'stock BCH6/OOB mismatch at page {start + chunk}')
            checked += 1
    return checked


def inner_image(raw, epoch):
    if not raw or len(raw) > MAX_RAW or not 0 <= epoch <= 0xffffffff:
        raise ValueError('raw size or timestamp outside conservative bounds')
    payload = lzma.compress(raw, format=lzma.FORMAT_ALONE, filters=[{
        'id': lzma.FILTER_LZMA1, 'dict_size': 8 * 1024 * 1024,
        'lc': 3, 'lp': 0, 'pb': 2, 'mode': lzma.MODE_NORMAL,
        'nice_len': 64, 'mf': lzma.MF_BT4,
    }])
    # Bismarck reads low 32 bits of the LZMA-alone uncompressed size.
    payload = payload[:5] + struct.pack('<Q', len(raw)) + payload[13:]
    if lzma.decompress(payload, format=lzma.FORMAT_ALONE) != raw:
        raise ValueError('LZMA round-trip failed')
    if 64 + len(payload) > MAX_INNER:
        raise ValueError('compressed image exceeds stock preloader bitmap budget')
    header = struct.pack('>7I4B32s', 0x27051956, 0, epoch, len(payload),
                         0x83000000, 0x83000000, zlib.crc32(payload),
                         17, 5, 5, 3, b'U-Boot')
    header = header[:4] + struct.pack('>I', zlib.crc32(header)) + header[8:]
    return header + payload


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--binary', required=True, type=Path)
    p.add_argument('--elf', required=True, type=Path)
    p.add_argument('--output', required=True, type=Path)
    p.add_argument('--reference-oob', type=Path)
    args = p.parse_args()
    raw = args.binary.read_bytes()
    validate_image(raw, args.elf.read_bytes())
    image = inner_image(raw, int(os.environ.get('SOURCE_DATE_EPOCH', '0')))
    args.output.mkdir(parents=True, exist_ok=False)
    (args.output / 'u-boot.bismarck.uimg').write_bytes(image)
    manifest = {
        'installation_ready': False,
        'status': 'candidate: RAM validation and NAND update/recovery gates pending',
        'load': '0x83000000', 'entry': '0x83000000',
        'raw_bytes': len(raw), 'inner_bytes': len(image),
        'inner_limit_bytes': MAX_INNER, 'page_count': (len(image) + PAGE - 1) // PAGE,
        'raw_sha256': hashlib.sha256(raw).hexdigest(),
        'inner_sha256': hashlib.sha256(image).hexdigest(),
        'raw_crc32': f'{zlib.crc32(raw):08x}',
        'protected_data_ranges': [['0x00000000', '0x00040000'], ['0x000c0000', '0x08000000']],
        'redundancy_is_not_atomic_ab': True,
    }
    if args.reference_oob:
        manifest['stock_bch_pages_matched'] = check_reference(args.reference_oob.read_bytes())
        count = manifest['page_count']
        copies = []
        for index in (0, 1):
            wire = b''.join(page_with_oob(image[chunk * PAGE:(chunk + 1) * PAGE],
                                         index, chunk, count) for chunk in range(count))
            wire += b'\xff' * ((PAGES_PER_COPY - count) * (PAGE + SPARE))
            name = f'u-boot.copy{index}.raw-oob.candidate'
            (args.output / name).write_bytes(wire)
            copies.append({'name': name, 'physical_data_offset': hex(0x40000 + index * 0x40000),
                           'data_extent_bytes': 0x40000, 'raw_oob_bytes': len(wire),
                           'sha256': hashlib.sha256(wire).hexdigest()})
        manifest['copies'] = copies
    (args.output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()

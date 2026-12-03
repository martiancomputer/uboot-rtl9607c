#!/usr/bin/env python3
"""Explicit, RAM-only negative protocol tests on an installed receiver."""
import argparse
import json
import struct
import time
import zlib
from upload import BASE, DEST, Port


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('device')
    p.add_argument('--log', required=True)
    a = p.parse_args()
    port = Port(a.device, a.log)
    records = []
    try:
        port.cli('')
        def start(length, crc=0):
            command = f'call 0x{BASE:x} 1 0x{length:x} 0x{crc:x}\r'
            for c in command.encode():
                port.send(bytes([c]))
                time.sleep(.002)
            return port.read_until(lambda b: b'BRX1 READY\r\n' in b or b'\n]' in b)

        def finish(expected):
            reply = port.read_until(lambda b: b'\n]' in b)
            want = f'$=0x{expected & 0xffffffff:08x}'.encode()
            assert want in reply, repr(reply)
            return reply

        original = port.word(DEST)
        for length in (0, 0x100001, 0xffffffff):
            reply = start(length)
            assert b'$=0xffffffea' in reply, repr(reply)
            assert port.word(DEST) == original
            records.append({'test': f'reject_length_{length:x}', 'pass': True})
        for label, header, payload, error in (
            ('reject_bad_magic', (0, 0, 4, 0), b'', -22),
            ('reject_offset', (0x42525831, 0xffffffff, 4, 0), b'', -22),
            ('reject_oversized_chunk', (0x42525831, 0, 257, 0), b'', -22),
            ('reject_zero_chunk', (0x42525831, 0, 0, 0), b'', -22),
            ('reject_bad_chunk_crc', (0x42525831, 0, 4, 0), b'test', -74),
        ):
            assert b'READY' in start(4)
            port.send(struct.pack('>4I', *header) + payload)
            finish(error)
            assert port.word(DEST) == original
            records.append({'test': label, 'pass': True})
        assert b'READY' in start(4)
        before = time.monotonic()
        finish(-110)
        elapsed = time.monotonic() - before
        assert .5 < elapsed < 5, elapsed
        assert port.word(DEST) == original
        records.append({'test': 'receive_timeout', 'seconds': elapsed, 'pass': True})
        # Full-message CRC is independent of each packet's CRC.
        data = b'test'
        assert b'READY' in start(4, zlib.crc32(data) ^ 1)
        port.send(struct.pack('>4I', 0x42525831, 0, 4, zlib.crc32(data)) + data)
        reply = port.read_until(lambda b: b'\n]' in b)
        assert b'\x06' in reply and b'$=0xffffffb6' in reply, repr(reply)
        # Handoff must stay disarmed after that failure.
        reply = port.cli(f'call 0x{BASE:x} 2 4 0 0x48414e44')
        assert '$=0xffffffea' in reply, reply
        port.cli(f'ew 0x{DEST:x} 0x{original:08x}')
        assert port.word(DEST) == original
        records.append({'test': 'reject_bad_image_crc_and_disarm_handoff', 'pass': True})
        print(json.dumps(records, indent=2))
    finally:
        port.close()


if __name__ == '__main__':
    main()

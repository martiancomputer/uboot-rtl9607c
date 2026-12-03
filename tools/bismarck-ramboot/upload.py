#!/usr/bin/env python3
"""RAM-only Bismarck CLI installer and bounded UART transfer client."""
import argparse
import errno
import fcntl
import json
import os
from pathlib import Path
import re
import select
import struct
import termios
import time
import tty
import zlib

BASE = 0xA1000000
CODE_LIMIT = 0xA1008000
DEST = 0xA3000000
MAX_IMAGE = 0x100000


class AutobootWaiter:
    """One-shot interruption; a return to Bismarck is a failed handoff."""
    def __init__(self, send, interrupt=True):
        self.send = send
        self.interrupt = interrupt
        self.interrupted = False

    def __call__(self, data):
        if b'Phoebus# ' in data:
            return True
        if re.search(rb'(?:^|\n)\]\s*$', data):
            raise RuntimeError('handoff returned to the Bismarck CLI')
        if self.interrupt and not self.interrupted and b'stop autoboot' in data.lower():
            self.send(b' ')
            self.interrupted = True
        return False


def validate_image(image, elf):
    """Require a matching ELF32 big-endian MIPS executable at our fixed entry."""
    if len(elf) < 52 or elf[:7] != b'\x7fELF\x01\x02\x01':
        raise ValueError('ELF32 big-endian metadata required')
    h = struct.unpack_from('>HH5I6H', elf, 16)
    etype, machine, version, entry, phoff = h[:5]
    phsize, phnum = h[8:10]
    shoff, shsize, shnum = h[5], h[10], h[11]
    if (etype, machine, version, entry, phsize) != (2, 8, 1, 0x83000000, 32):
        raise ValueError('ELF does not match fixed MIPS entry/ABI')
    if not 0 < phnum <= 32 or phoff + phnum * phsize > len(elf):
        raise ValueError('invalid ELF program table')
    if shsize != 40 or not 0 < shnum <= 256 or shoff + shnum * shsize > len(elf):
        raise ValueError('invalid ELF section table')
    saw_entry = False
    for off in range(phoff, phoff + phnum * phsize, phsize):
        kind, fileoff, va, pa, filesz, memsz, flags, align = struct.unpack_from('>8I', elf, off)
        if kind != 1:
            continue
        rel = va - 0x83000000
        if (rel < 0 or pa != va or filesz > memsz or memsz > MAX_IMAGE or
                rel > MAX_IMAGE - memsz or fileoff + filesz > len(elf) or
                rel + filesz > len(image)):
            raise ValueError('ELF segment outside permitted load area')
        # U-Boot's objcopy fills holes between allocatable sections with 0xff;
        # the corresponding ELF segment padding is zero. Reconstruct that exact
        # build transformation rather than allowing arbitrary byte differences.
        expected = bytearray(b'\xff' * filesz)
        for so in range(shoff, shoff + shnum * shsize, shsize):
            _, stype, sflags, sva, sfile, ssize, _, _, _, _ = struct.unpack_from('>10I', elf, so)
            if not sflags & 2 or stype == 8 or not ssize:
                continue
            if sva >= va and sva + ssize <= va + filesz:
                if sfile + ssize > len(elf):
                    raise ValueError('truncated ELF section')
                expected[sva - va:sva - va + ssize] = elf[sfile:sfile + ssize]
        if image[rel:rel + filesz] != expected:
            raise ValueError('raw image does not match ELF segment')
        saw_entry |= va == entry and filesz > 0 and bool(flags & 1)
    if not saw_entry:
        raise ValueError('entry is not in a matching executable load segment')


class Port:
    def __init__(self, device, log):
        self.fd = os.open(device, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            fcntl.flock(self.fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BaseException:
            os.close(self.fd)
            raise
        self.old = termios.tcgetattr(self.fd)
        tty.setraw(self.fd)
        cfg = termios.tcgetattr(self.fd)
        cfg[2] |= termios.CLOCAL | termios.CREAD
        cfg[2] &= ~termios.HUPCL
        cfg[4] = cfg[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, cfg)
        self.safe_termios = cfg
        self.log = open(log, 'ab', buffering=0)

    def close(self):
        # Never restore host-side echo/canonical mode on a device console:
        # it can feed asynchronous device logs back into the device's shell.
        # The next terminal client sets its own preferences. Keep HUPCL off
        # as well, so closing cannot toggle reset wiring.
        try:
            termios.tcsetattr(self.fd, termios.TCSANOW, self.safe_termios)
        finally:
            os.close(self.fd)
            self.log.close()

    def send(self, data):
        deadline = time.monotonic() + 10
        while data:
            if time.monotonic() >= deadline:
                raise TimeoutError('serial transmit stalled')
            if select.select([], [self.fd], [], .2)[1]:
                n = os.write(self.fd, data)
                if n <= 0:
                    raise OSError('serial write returned zero')
                data = data[n:]

    def read_until(self, predicate, timeout=4):
        end = time.monotonic() + timeout
        data = b''
        while time.monotonic() < end:
            if select.select([self.fd], [], [], .1)[0]:
                b = os.read(self.fd, 65536)
                if not b:
                    raise OSError('serial disconnected')
                self.log.write(b)
                data += b
                if len(data) > 1024 * 1024:
                    raise ValueError('unbounded serial reply')
                if predicate(data):
                    return data
        raise TimeoutError(repr(data[-512:]))

    def cli(self, command):
        # Character pacing avoids overrunning the preloader's tiny UART FIFO.
        for c in command.encode() + b'\r':
            self.send(bytes([c]))
            time.sleep(.002)
        data = self.read_until(lambda b: bool(re.search(rb'(?:^|\n)\]$', b)))
        if b'unknown' in data.lower() or b'unsupported' in data.lower():
            raise RuntimeError(repr(data))
        return data.decode(errors='replace')

    def word(self, address):
        data = self.cli(f'dw 0x{address:08x}')
        m = re.search(r'\$=0x([0-9a-fA-F]{8})', data)
        if not m:
            raise ValueError(data)
        return int(m[1], 16)

    def install(self, data):
        if not data or len(data) > CODE_LIMIT - BASE or len(data) % 4:
            raise ValueError('invalid receiver code size/alignment')
        for off in range(0, len(data), 4):
            value = int.from_bytes(data[off:off + 4], 'big')
            self.cli(f'ew 0x{BASE + off:08x} 0x{value:08x}')
        for off in range(0, len(data), 4):
            if self.word(BASE + off) != int.from_bytes(data[off:off + 4], 'big'):
                raise ValueError(f'code readback mismatch at offset {off:x}')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('device')
    p.add_argument('--log', required=True)
    sub = p.add_subparsers(dest='action', required=True)
    q = sub.add_parser('read')
    q.add_argument('addresses', nargs='+', type=lambda x: int(x, 0))
    sub.add_parser('probe')
    q = sub.add_parser('install')
    q.add_argument('binary', type=Path)
    sub.add_parser('snapshot')
    q = sub.add_parser('status')
    q.add_argument('symbols', type=Path)
    q = sub.add_parser('transfer')
    q.add_argument('image', type=Path)
    q.add_argument('--elf', required=True, type=Path)
    q.add_argument('--manifest', required=True, type=Path)
    q = sub.add_parser('handoff')
    q.add_argument('image', type=Path)
    q.add_argument('--elf', required=True, type=Path)
    q.add_argument('--manifest', required=True, type=Path)
    args = p.parse_args()
    port = Port(args.device, args.log)
    try:
        port.cli('')
        if args.action == 'read':
            for addr in args.addresses:
                print(f'{addr:08x}: {port.word(addr):08x}', flush=True)
        elif args.action == 'probe':
            # addiu v0,zero,0x1234; jr ra; nop. No stack, stores or CP0 writes.
            code = bytes.fromhex('2402123403e0000800000000')
            saved = b''.join(port.word(BASE + x).to_bytes(4, 'big') for x in range(0, 12, 4))
            try:
                port.install(code)
                result = port.cli(f'call 0x{BASE:08x}')
                if '$=0x00001234' not in result:
                    raise ValueError(result)
                print(result)
            finally:
                port.install(saved)
        elif args.action == 'install':
            port.install(args.binary.read_bytes())
            # Explicit initialization also disarms state left by an older copy.
            reply = port.cli(f'call 0x{BASE:08x} 0')
            if '$=0x00000000' not in reply:
                raise ValueError(reply)
            print('Receiver installed, every word verified, snapshot passed; handoff disarmed.')
        elif args.action == 'snapshot':
            print(port.cli(f'call 0x{BASE:08x} 0'))
        elif args.action == 'status':
            matches = re.findall(r'^([0-9a-fA-F]+)\s+\w\s+result$', args.symbols.read_text(), re.M)
            if len(matches) != 1:
                raise ValueError('receiver result symbol missing or ambiguous')
            address = int(matches[0], 16)
            if address < BASE or address > CODE_LIMIT - 25 * 4 or address % 4:
                raise ValueError('status address outside receiver reservation')
            keys = ('magic status received crc32 uart_lsr incoming_sp incoming_gp cp0_status '
                    'config config1 wired entryhi ebase count_start count_end '
                    'dcache_callback icache_callback version timer_hz count_hz timeout_reason '
                    'calibration_count calibration_lx elapsed_ticks_lo elapsed_ticks_hi').split()
            values = {key: port.word(address + i * 4) for i, key in enumerate(keys)}
            if values['magic'] != 0x42525831 or values['version'] != 2:
                raise ValueError('receiver status version mismatch')
            values['elapsed_ticks'] = values.pop('elapsed_ticks_lo') | values.pop('elapsed_ticks_hi') << 32
            values['elapsed_seconds'] = (values['elapsed_ticks'] / values['timer_hz']
                                         if values['timer_hz'] else None)
            values['status_signed'] = (values['status'] - 0x100000000
                                        if values['status'] & 0x80000000 else values['status'])
            values['status_name'] = (errno.errorcode.get(-values['status_signed'], 'UNKNOWN')
                                      if values['status_signed'] else 'OK')
            values['timeout_label'] = {0: 'none', 1: 'rx_idle', 2: 'tx_idle',
                                       3: 'overall', 4: 'timer_stalled',
                                       5: 'clock_changed', 6: 'invalid_clock',
                                       7: 'calibration_failed'}.get(values['timeout_reason'], 'unknown')
            print(json.dumps(values, indent=2))
        elif args.action in ('transfer', 'handoff'):
            import hashlib
            image = args.image.read_bytes()
            if not image or len(image) > MAX_IMAGE or len(image) % 4:
                raise ValueError('invalid image length')
            validate_image(image, args.elf.read_bytes())
            crc = zlib.crc32(image)
            sha = hashlib.sha256(image).hexdigest()
            if args.action == 'transfer':
                # Separate from cli(): receiver intentionally withholds the prompt.
                command = f'call 0x{BASE:08x} 1 0x{len(image):x} 0x{crc:08x}\r'
                for c in command.encode():
                    port.send(bytes([c]))
                    time.sleep(.002)
                ready = port.read_until(lambda b: b'BRX1 READY\r\n' in b or
                                        bool(re.search(rb'(?:^|\n)\]\s*$', b)))
                if b'BRX1 READY\r\n' not in ready:
                    raise RuntimeError(f'receiver refused transfer: {ready!r}; read receiver status')
                start = time.monotonic()
                for off in range(0, len(image), 256):
                    data = image[off:off + 256]
                    frame = struct.pack('>4I', 0x42525831, off, len(data), zlib.crc32(data)) + data
                    # ESP USB/UART bridges may accept a large USB write while
                    # silently dropping UART bytes. Bound each burst below FIFO
                    # capacity and pace below the 115200-baud wire rate.
                    for pos in range(0, len(frame), 16):
                        port.send(frame[pos:pos + 16])
                        time.sleep(.002)
                    reply = port.read_until(lambda b: b'\x06' in b or b'\n]' in b)
                    if not reply.startswith(b'\x06'):
                        raise RuntimeError(f'receiver rejected offset {off}: {reply!r}')
                    if off + len(data) < len(image) and reply != b'\x06':
                        raise RuntimeError(f'receiver left transfer mode at offset {off}: {reply!r}')
                    # Final ACK may be coalesced with the CLI result.
                    tail = reply[1:]
                if b'\n]' not in tail:
                    tail += port.read_until(lambda b: b'\n]' in b)
                if b'$=0x00000000' not in tail:
                    raise RuntimeError(f'whole-image CRC failed: {tail!r}')
                manifest = {'length': len(image), 'crc32': f'{crc:08x}', 'sha256': sha,
                            'destination_uncached': f'{DEST:08x}', 'entry_cached': '83000000',
                            'seconds': time.monotonic() - start, 'verified_by_receiver': True}
                args.manifest.write_text(json.dumps(manifest, indent=2) + '\n')
                print(json.dumps(manifest, indent=2))
            else:
                m = json.loads(args.manifest.read_text())
                if (m.get('sha256') != sha or m.get('length') != len(image) or
                        m.get('crc32') != f'{crc:08x}' or not m.get('verified_by_receiver')):
                    raise ValueError('no matching verified transfer manifest')
                command = f'call 0x{BASE:08x} 2 0x{len(image):x} 0x{crc:08x} 0x48414e44\r'
                for c in command.encode():
                    port.send(bytes([c]))
                    time.sleep(.002)
                data = port.read_until(AutobootWaiter(port.send), timeout=25)
                print(data.decode(errors='replace'))
    finally:
        port.close()


if __name__ == '__main__':
    main()

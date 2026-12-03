#!/usr/bin/env python3
import unittest
import io
import os
from types import SimpleNamespace
from upload import AutobootWaiter, Port


class Autoboot(unittest.TestCase):
    def test_fragmentation_and_one_shot(self):
        sent = []
        wait = AutobootWaiter(sent.append)
        data = b''
        for c in b'\x1b[2K\rHit any key to STOP AUTOBOOT: 3\rstop autoboot: 2\r':
            data += bytes([c])
            self.assertFalse(wait(data))
        self.assertEqual(sent, [b' '])
        self.assertTrue(wait(data + b'\r\nPhoebus# '))

    def test_already_at_prompt(self):
        sent = []
        self.assertTrue(AutobootWaiter(sent.append)(b'Phoebus# '))
        self.assertEqual(sent, [])

    def test_no_output(self):
        self.assertFalse(AutobootWaiter(lambda b: self.fail())(b''))

    def test_failed_handoff(self):
        with self.assertRaisesRegex(RuntimeError, 'Bismarck'):
            AutobootWaiter(lambda b: None)(b'call failed\r\n]')

    def test_unrelated_banner(self):
        sent = []
        self.assertFalse(AutobootWaiter(sent.append)(b'Booting Linux\n'))
        self.assertEqual(sent, [])

    def test_bounded_no_output(self):
        read, write = os.pipe()
        try:
            port = SimpleNamespace(fd=read, log=io.BytesIO())
            with self.assertRaises(TimeoutError):
                Port.read_until(port, lambda b: False, timeout=.01)
        finally:
            os.close(read); os.close(write)

    def test_disconnect(self):
        read, write = os.pipe()
        os.close(write)
        try:
            port = SimpleNamespace(fd=read, log=io.BytesIO())
            with self.assertRaises(OSError):
                Port.read_until(port, lambda b: False, timeout=.1)
        finally:
            os.close(read)


if __name__ == '__main__': unittest.main()

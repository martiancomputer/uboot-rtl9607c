#!/usr/bin/env python3
"""A closed capture must not reflect device logs back into a root console."""
import os
import pty
import select
import tempfile
import termios
import unittest
from upload import Port

class SerialMode(unittest.TestCase):
    def test_close_keeps_raw_no_echo_without_hangup(self):
        master, slave = pty.openpty()
        try:
            initial = termios.tcgetattr(slave)
            initial[3] |= termios.ECHO | termios.ICANON
            termios.tcsetattr(slave, termios.TCSANOW, initial)
            with tempfile.NamedTemporaryFile() as log:
                port = Port(os.ttyname(slave), log.name)
                port.close()
            flags = termios.tcgetattr(slave)
            self.assertFalse(flags[3] & (termios.ECHO | termios.ICANON))
            self.assertFalse(flags[2] & termios.HUPCL)
            os.write(master, b'background-log-with-shell-quotes\n')
            self.assertFalse(select.select([master], [], [], .1)[0],
                             'device output was echoed back toward the device')
        finally:
            os.close(master)
            os.close(slave)

if __name__ == '__main__':
    unittest.main()

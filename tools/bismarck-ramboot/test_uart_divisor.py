#!/usr/bin/env python3
"""Check the RTL9607C period quirk against independent nearest-divisor math."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = r'''
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include "rtl9607c_uart.h"
int main(void)
{
    unsigned int rates[] = {9600, 19200, 38400, 57600, 115200,
                            230400, 460800, 921600};
    unsigned int clocks[] = {200000000, 197235200, UINT_MAX};
    for (unsigned int c = 0; c < sizeof(clocks)/sizeof(clocks[0]); c++) {
        for (unsigned int i = 0; i < sizeof(rates)/sizeof(rates[0]); i++) {
            unsigned int clock = clocks[c], baud = rates[i];
            unsigned int got = rtl9607c_uart_divisor(clock, baud);
            unsigned long long numerator = (unsigned long long)clock - 24ULL*baud;
            unsigned int expected = (numerator + 8ULL*baud) / (16ULL*baud);
            assert(got == expected);
        }
    }
    assert(rtl9607c_uart_divisor(200000000, 115200) == 107);
    assert(rtl9607c_uart_divisor(200000000, 921600) == 12);
    assert(200000000 / (16 * 12 + 24) == 925925);
    assert(!rtl9607c_uart_divisor(200000000, 0));
    assert(!rtl9607c_uart_divisor(200000000, UINT_MAX));
    assert(!rtl9607c_uart_divisor(200000000, 5000001));
    puts("PASS: RTL9607C UART divisor, clock extremes, 115200 and 921600");
}
'''
with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    (work / 'test.c').write_text(source)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-iquote', str(root / 'include'),
                    '-o', str(work / 'test'), str(work / 'test.c')], check=True)
    subprocess.run([str(work / 'test')], check=True)

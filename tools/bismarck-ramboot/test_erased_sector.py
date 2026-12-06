#!/usr/bin/env python3
"""Compare the real blank-sector predicate with its full-scan definition."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / 'drivers/mtd/rtl9607c-spinand-ro.c').read_text()
start = source.index('static int erased_sector(')
end = source.index('\nstatic int bch_decode(', start)
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    test = root / 'test.c'
    test.write_text('''#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
#define hweight8(x) __builtin_popcount((uint8_t)(x))
#define hweight32(x) __builtin_popcount((uint32_t)(x))
typedef uint32_t u32;
static u32 load_unaligned(const u32 *p){u32 v;memcpy(&v,p,4);return v;}
#define get_unaligned(p) load_unaligned(p)
''' + source[start:end] + '''
static void check(u8 *bytes) {
 unsigned flips = 0;
 for (unsigned i = 0; i < 528; ++i) flips += hweight8(~bytes[i]);
 assert(erased_sector(bytes, bytes + 512) == (flips <= 4 ? (int)flips : -1));
}
int main(void) {
 u8 bytes[528]; uint32_t random = 1;
 memset(bytes, 255, sizeof bytes); check(bytes);
 /* Every value at every data/tag byte includes each boundary position. */
 for (unsigned pos = 0; pos < 528; ++pos)
  for (unsigned value = 0; value < 256; ++value) {
   memset(bytes, 255, sizeof bytes); bytes[pos] = value; check(bytes);
  }
 /* Exercise cumulative errors across multiple data and tag bytes. */
 for (unsigned trial = 0; trial < 10000; ++trial) {
  memset(bytes, 255, sizeof bytes);
  for (unsigned bit = 0; bit < trial % 32; ++bit) {
   random = random * 1664525u + 1013904223u;
   unsigned position = random % (528 * 8);
   bytes[position / 8] &= ~(1u << (position % 8));
  }
  check(bytes);
 }
 return 0;
}
''')
    executable = root / 'test'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(test), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('PASS actual erased-sector predicate: all single-byte values/positions and cumulative data/tag errors match full scan')

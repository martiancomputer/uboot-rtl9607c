#!/usr/bin/env python3
"""Run compiler-generated o32 division against production U-Boot objects in QEMU."""
import argparse
from pathlib import Path
import random
import subprocess
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--build', required=True, type=Path)
p.add_argument('--cross', required=True)
p.add_argument('--qemu', required=True)
a = p.parse_args()
build = a.build.resolve()
rng = random.Random(0x9607c)
vectors = [(0x100000, 0x20000), (0, 1), (1, 1), ((1 << 64)-1, 1),
           ((1 << 64)-1, (1 << 64)-1), (1 << 63, 3), (1 << 63, 1 << 32),
           (1 << 63, (1 << 32)+1), (1, (1 << 64)-1)]
for _ in range(512):
    vectors.append((rng.getrandbits(64), rng.getrandbits(32) or 1))
    vectors.append((rng.getrandbits(64), rng.getrandbits(64) or 1))
rows = ',\n'.join('{0x%xULL,0x%xULL,0x%xULL}' % (n,d,n//d) for n,d in vectors)
source = '''typedef unsigned long long u64;
static volatile u64 vectors[][3] = {''' + rows + '''};
int run(void) {
 for (unsigned i=0;i<sizeof(vectors)/sizeof(vectors[0]);i++)
  if (vectors[i][0]/vectors[i][1] != vectors[i][2]) return 1;
 return 0;
}
'''
entry = '''.set noreorder
.text
.globl _start
_start:
 jal run
 nop
 move $4,$2
 li $2,4001
 syscall
 break
'''
with tempfile.TemporaryDirectory(prefix='mips-div64-') as temp:
    tmp = Path(temp)
    (tmp/'test.c').write_text(source)
    (tmp/'entry.S').write_text(entry)
    subprocess.run([a.cross+'gcc','-Os','-EB','-mips32r2','-mabi=32',
                    '-msoft-float','-mno-abicalls','-fno-pic','-fno-pie','-G0',
                    '-ffreestanding','-fno-builtin','-nostdlib','-static',
                    '-Wl,-e,_start',str(tmp/'entry.S'),str(tmp/'test.c'),
                    str(build/'arch/mips/lib/udivdi3.o'),str(build/'lib/div64.o'),
                    str(build/'arch/mips/lib/lshrdi3.o'),'-o',str(tmp/'test')],check=True)
    subprocess.run([a.qemu,str(tmp/'test')],check=True,timeout=15)
print('PASS production big-endian o32 division ABI:',len(vectors),'vectors, including 1 MiB / 128 KiB and 64-bit divisors')

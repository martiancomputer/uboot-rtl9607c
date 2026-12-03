#!/usr/bin/env python3
"""Test real timing arithmetic/clock decode with simulated frequency and wraps."""
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
program = r'''
#include <assert.h>
#include <stdio.h>
#include "timing.h"
#include "rtl9607c_clock.h"
int main(void) {
    unsigned mhz[] = {900, 1300, 1400};
    for (unsigned i=0; i<3; i++) {
        unsigned cpu=rtl9607c_cpu_hz((mhz[i]/50-2)<<16,0,0);
        assert(cpu == mhz[i]*1000000u);
        assert(brx_calibration_ok(cpu/2/50,4000000u/50,cpu/2,4000000u));
        assert(!brx_calibration_ok(cpu/50,4000000u/50,cpu/2,4000000u));
    }
    assert(rtl9607c_cpu_hz(63u<<16,0,0)==0);
    assert(rtl9607c_cpu_hz(16u<<16,1u<<18,0)==450000000u);
    assert(rtl9607c_cpu_hz(16u<<16,0,0x11)==450000000u);
    assert(rtl9607c_cpu_hz(9u<<16,0,0x71)==4296875u);
    struct brx_time t={.hz=4000000,.last=BRX_TICK_MASK-100};
    assert(!brx_advance(&t,99)); assert(t.elapsed==200);
    /* At 4MHz, 180s crosses the 28-bit counter twice. */
    unsigned now=99;
    for(unsigned i=0;i<7200;i++) {
        now=(now+100000)&BRX_TICK_MASK; assert(!brx_advance(&t,now));
    }
    assert(t.elapsed==720000200ull);
    t.elapsed=180ull*t.hz-1; t.last=2*t.hz-1;
    assert(brx_deadline(&t,0)==0);
    t.last++; assert(brx_deadline(&t,0)==1);
    t.elapsed++; assert(brx_deadline(&t,0)==3);
    t.elapsed=0; t.last=10;
    assert(brx_deadline(&t,BRX_TICK_MASK-10)==0);
    t.last=now;
    for(unsigned i=0;i<999999;i++) assert(!brx_advance(&t,now));
    assert(brx_advance(&t,now)==-1);
    puts("Clock decode, 900/1300/1400 calibration, repeated wrap and stall tests passed");
}
'''
with tempfile.TemporaryDirectory(prefix='brx-timing-') as temp:
    src=Path(temp)/'test.c';exe=Path(temp)/'test'
    src.write_text(program)
    subprocess.run(['cc','-O1','-g','-Wall','-Wextra','-Werror',
                    '-fsanitize=address,undefined','-iquote',str(here),
                    '-iquote',str(here.parents[1]/'include'),str(src),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)

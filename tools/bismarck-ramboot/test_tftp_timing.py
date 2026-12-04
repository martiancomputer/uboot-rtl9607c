#!/usr/bin/env python3
"""Verify the production TFTP rate excludes setup while counting data retries."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / 'net/tftp.c').read_text()
timing = source[source.index('static void tftp_start_timing(void)'):
                source.index('static void tftp_send(void)\n{')]
prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
typedef unsigned long ulong;
typedef uint64_t u64;
#define div64_u64(a, b) ((a) / (b))
#define NETLOOP_SUCCESS 42
static ulong now, time_start, time_connected, net_boot_file_size = 26827952;
static bool tftp_connected, tftp_put_active = true;
static uint64_t rate;
static int state;
static char *tftp_filename;
static ulong tftp_load_addr;
static ulong get_timer(ulong base) { return now - base; }
static void print_size(u64 size, const char *suffix) { (void)suffix; rate = size; }
static void led_activity_off(void) {}
#define map_sysmem(addr, len) (addr)
#define efi_set_bootdev(a, b, f, addr, size) do { (void)(f); (void)(addr); } while (0)
static void net_set_state(int value) { state = value; }
'''
suffix = r'''
int main(void) {
	now = 100;
	tftp_start_timing();
	now += 5000;
	tftp_mark_connected();
	now += 400;
	tftp_mark_connected(); /* Duplicate OACK must not move the start time. */
	now += 540;
	tftp_complete();
	assert(state == NETLOOP_SUCCESS && time_connected - time_start == 5000);
	assert(rate == UINT64_C(26827952) * 1000 / 940);

	now = ~0UL - 200;
	tftp_start_timing();
	now += 100;
	tftp_mark_connected();
	now += 600;
	tftp_complete();
	assert(time_connected - time_start == 100);
	assert(rate == UINT64_C(26827952) * 1000 / 600);

	tftp_start_timing();
	assert(!tftp_connected);
	tftp_mark_connected();
	rate = 0;
	tftp_complete(); /* A sub-millisecond transfer must not divide by zero. */
	assert(!rate);
}
'''
with tempfile.TemporaryDirectory() as temporary:
    path = Path(temporary)
    (path / 'timing.c').write_text(prefix + timing + suffix)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                    str(path / 'timing.c'), '-o', str(path / 'timing')], check=True)
    subprocess.run([str(path / 'timing')], check=True)
print('PASS: setup separation, duplicate reply, timer wrap and sub-millisecond transfer')

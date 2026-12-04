#!/usr/bin/env python3
"""Exercise the production OACK parser under ASan/UBSan, including malformed input."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / 'net/tftp.c').read_text()
start = source.index('\tcase TFTP_OACK: {')
end = source.index('\tcase TFTP_DATA:', start)
case = source[start:end]
prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
typedef unsigned char uchar;
typedef unsigned long ulong;
#define CONFIG_TFTP_TSIZE 1
#define IS_ENABLED(x) 1
#define debug(...) ((void)0)
enum { STATE_SEND_RRQ, STATE_SEND_WRQ, STATE_OACK, STATE_DATA, STATE_INVALID_OPTION };
enum { TFTP_OACK = 6 };
static int tftp_state, sends, timeout_count, tftp_remote_port;
static unsigned tftp_block_size, tftp_windowsize, tftp_next_ack, tftp_tsize;
static unsigned tftp_block_size_option = 1468, tftp_window_size_option = 128;
static unsigned timeout_ms = 5000;
static void tftp_timeout_handler(void) {}
static void net_set_timeout_handler(unsigned t, void (*cb)(void)) { (void)t; (void)cb; }
static void tftp_send(void) { sends++; }
static void tftp_mark_connected(void) {}
static void parse(uchar *pkt, unsigned len) {
    unsigned src = 1234;
    int i;
    switch (TFTP_OACK) {
'''
suffix = r'''
    }
}
static void reset(void) {
    tftp_state = STATE_SEND_RRQ; sends = 0; timeout_count = 0;
    tftp_block_size = 512; tftp_windowsize = 1;
}
static void reject(const char *p, size_t n) {
    reset(); parse((uchar *)p, n); assert(tftp_state == STATE_INVALID_OPTION);
}
int main(void) {
    const char good[] = "blksize\0" "1468\0" "windowsize\0" "128\0" "timeout\0" "5\0";
    reset(); parse((uchar *)good, sizeof(good) - 1);
    assert(sends == 1 && tftp_state == STATE_OACK && tftp_block_size == 1468 && tftp_windowsize == 128);
    reject("blksize\0" "0\0", 10);
    const char duplicate[] = "blksize\0" "512\0" "blksize\0" "1468\0";
    reject(duplicate, sizeof(duplicate) - 1);
    const char overflow[] = "blksize\0" "4294967296\0";
    reject(overflow, sizeof(overflow) - 1);
    const char negative[] = "blksize\0" "-1\0";
    reject(negative, sizeof(negative) - 1);
    const char oversized[] = "windowsize\0" "129\0";
    reject(oversized, sizeof(oversized) - 1);
    const char missing[] = "blksize\0";
    reject(missing, sizeof(missing) - 1);
    reset(); parse((uchar *)"blksize", 7); assert(!sends && tftp_state == STATE_SEND_RRQ);
    reset(); tftp_state = STATE_DATA; parse((uchar *)good, sizeof(good) - 1);
    assert(!sends && tftp_state == STATE_DATA && tftp_block_size == 512);
    for (unsigned trial = 0; trial < 50000; trial++) {
        unsigned n = rand() % 128;
        uchar *buf = malloc(n ? n : 1);
        assert(buf);
        for (unsigned j = 0; j < n; j++) buf[j] = rand() % 256;
        reset(); parse(buf, n); free(buf);
    }
    puts("Production OACK parser: regression cases and 50,000 malformed inputs passed ASan/UBSan");
}
'''
with tempfile.TemporaryDirectory(prefix='uboot-tftp-test-') as temp:
    c = Path(temp) / 'test.c'
    exe = Path(temp) / 'test'
    c.write_text(prefix + case + suffix)
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

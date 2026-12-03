/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Standalone, polled UART receiver. No NAND/controller/PLL/DDR writes. */
typedef unsigned int u32;
typedef unsigned long long u64;
typedef unsigned char u8;
#include "timing.h"
#include "../../include/rtl9607c_clock.h"
_Static_assert(sizeof(u32) == 4, "32-bit ABI required");
#define REG(a) (*(volatile u32 *)(a))
#define UART 0xb8002000u
#define DEST 0xa3000000u
#define ENTRY 0x83000000u
#define MAX_IMAGE 0x100000u
#define CHUNK 256u
#define LX_BASE 0xb8003210u
#define COOKIE 0x48414e44u

/* Read-only CP0 operations; Count is neither reset nor written. */
static u32 count(void) { u32 v; __asm__ volatile("mfc0 %0,$9" : "=r"(v)); return v; }
#define CP0(reg, sel) ({ u32 v; __asm__ volatile("mfc0 %0,$" #reg "," #sel : "=r"(v)); v; })
static void sync_mem(void) { __asm__ volatile("sync" ::: "memory"); }
struct result {
    u32 magic, status, received, crc, uart_lsr;
    u32 incoming_sp, incoming_gp, status_cp0, config, config1;
    u32 wired, entryhi, ebase, count_start, count_end;
    u32 dcache_callback, icache_callback;
    u32 version, timer_hz, count_hz, timeout_reason, calibration_count, calibration_lx;
    u32 elapsed_ticks_lo, elapsed_ticks_hi;
};
volatile struct result result;
static u32 verified_len, verified_crc;
static struct brx_time timer;
static u32 pll0, pll3, cmu, lx_control, lx_source;
enum { BRX_RX_IDLE = 1, BRX_TX_IDLE, BRX_TOTAL, BRX_STALLED,
       BRX_CLOCK_CHANGED, BRX_INVALID_CLOCK, BRX_CALIBRATION };

static u32 ticks(void) { return REG(LX_BASE + 4) & BRX_TICK_MASK; }

static int clock_unchanged(void)
{
    return !((REG(0xb8000200u) ^ pll0) & 0x003f0000u) &&
           !((REG(0xb800020cu) ^ pll3) & 0x00040000u) &&
           !((REG(0xb8000380u) ^ cmu) & 0x73u) &&
           !((REG(LX_BASE + 8) ^ lx_control) & 0x1100ffffu) &&
           !((REG(0xbb01f054u) ^ lx_source) & 15u);
}

static int clock_init(void)
{
    u32 lx_hz, divisor, start_lx, start_count, delta, loops = 0;
    pll0 = REG(0xb8000200u); pll3 = REG(0xb800020cu); cmu = REG(0xb8000380u);
    lx_control = REG(LX_BASE + 8); lx_source = REG(0xbb01f054u);
    result.count_hz = rtl9607c_cpu_hz(pll0, pll3, cmu) / 2;
    divisor = lx_control & 0xffff;
    /* Read the existing preloader timer; never configure/reset it. */
    if (!result.count_hz || !divisor ||
        (lx_control & 0x11000000u) != 0x11000000u ||
        REG(LX_BASE) != BRX_TICK_MASK || (CP0(15, 1) & 0x3ff)) {
        result.timeout_reason = BRX_INVALID_CLOCK;
        return -95;
    }
    lx_hz = (1000000000u / ((lx_source & 15) + 5)) / divisor;
    if (lx_hz < 100000u || lx_hz > 20000000u) {
        result.timeout_reason = BRX_INVALID_CLOCK;
        return -95;
    }
    timer.hz = result.timer_hz = lx_hz;
    start_lx = ticks(); start_count = count();
    do {
        delta = (ticks() - start_lx) & BRX_TICK_MASK;
        if (++loops == 2000000u || (u32)(count() - start_count) > result.count_hz / 5) {
            result.timeout_reason = BRX_STALLED;
            return -110;
        }
    } while (delta < lx_hz / 50); /* 20 ms independent calibration window */
    result.calibration_count = count() - start_count;
    result.calibration_lx = delta;
    if (!brx_calibration_ok(result.calibration_count, delta, result.count_hz, lx_hz) ||
        !clock_unchanged()) {
        result.timeout_reason = BRX_CALIBRATION;
        return -95;
    }
    timer.last = ticks(); timer.elapsed = 0; timer.unchanged = 0;
    return 0;
}

static int expired(u32 start)
{
    u32 now = ticks();
    if (brx_advance(&timer, now)) {
        result.timeout_reason = BRX_STALLED;
        return 1;
    }
    int deadline = brx_deadline(&timer, start);
    if (deadline == 3) {
        result.timeout_reason = BRX_TOTAL;
        return 1;
    }
    return deadline;
}

static int tx(u8 byte)
{
    u32 start = ticks();
    while (!(REG(UART + 0x14) & 0x20000000u))
        if (expired(start)) {
            if (!result.timeout_reason) result.timeout_reason = BRX_TX_IDLE;
            return -1;
        }
    REG(UART) = (u32)byte << 24;
    return 0;
}

static int text(const char *s)
{
    while (*s) if (tx((u8)*s++)) return -1;
    return 0;
}

static int rx(u8 *byte)
{
    u32 start = ticks();
    do {
        if (expired(start)) {
            if (!result.timeout_reason) result.timeout_reason = BRX_RX_IDLE;
            return -110;
        }
        u32 lsr = REG(UART + 0x14);
        if (lsr & 0x8e000000u) {
            result.uart_lsr = lsr;
            if (lsr & 0x01000000u) (void)REG(UART);
            return -5; /* EIO: overrun/parity/framing/break/FIFO error */
        }
        if ((lsr & 0x8f000000u) == 0x01000000u) {
            *byte = REG(UART) >> 24;
            return 0;
        }
    } while (1);
}

static u32 be32(const u8 *b)
{
    return (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3];
}

static u32 crc_byte(u32 crc, u8 byte)
{
    crc ^= byte;
    for (u32 bit = 0; bit < 8; bit++)
        crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    return crc;
}

static int crc_memory(u32 length, u32 *value)
{
    u32 crc = ~0u;
    const volatile u8 *p = (const volatile u8 *)DEST;
    for (u32 i = 0; i < length; i++) {
        if (!(i & 4095)) {
            if (!clock_unchanged()) {
                result.timeout_reason = BRX_CLOCK_CHANGED;
                return -95;
            }
            if (brx_advance(&timer, ticks())) {
                result.timeout_reason = BRX_STALLED;
                return -110;
            }
            if (timer.elapsed >= 180ull * timer.hz) {
                result.timeout_reason = BRX_TOTAL;
                return -110;
            }
        }
        crc = crc_byte(crc, p[i]);
    }
    *value = ~crc;
    return 0;
}

static int receive(u32 length, u32 expected_crc)
{
    u8 header[16], data[CHUNK];
    u32 offset = 0;
    if (!length || length > MAX_IMAGE) return -22;
    if (text("BRX1 READY\r\n")) return -110;
    while (offset < length) {
        int err;
        if (!clock_unchanged()) {
            result.timeout_reason = BRX_CLOCK_CHANGED;
            return -95;
        }
        for (u32 i = 0; i < sizeof(header); i++)
            if ((err = rx(&header[i]))) return err;
        u32 n = be32(header + 8);
        if (be32(header) != 0x42525831u || be32(header + 4) != offset ||
            !n || n > CHUNK || n > length - offset) return -22;
        u32 crc = ~0u;
        for (u32 i = 0; i < n; i++) {
            if ((err = rx(&data[i]))) return err;
            crc = crc_byte(crc, data[i]);
        }
        if (~crc != be32(header + 12)) return -74; /* EBADMSG */
        volatile u8 *p = (volatile u8 *)(DEST + offset);
        for (u32 i = 0; i < n; i++) p[i] = data[i];
        sync_mem();
        offset += n;
        result.received = offset;
        /* ACK only a CRC-verified, committed chunk; stop-and-wait. */
        if (tx(0x06)) return -110;
    }
    u32 observed;
    int err = crc_memory(length, &observed);
    if (err) return err;
    result.crc = observed;
    if (observed != expected_crc) return -74;
    verified_len = length;
    verified_crc = expected_crc;
    return 0;
}

static void snapshot(void)
{
    /* entry wrapper has saved the original SP and GP above this C frame. */
    result.status_cp0 = CP0(12, 0);
    result.config = CP0(16, 0);
    result.config1 = CP0(16, 1);
    result.wired = CP0(6, 0);
    result.entryhi = CP0(10, 0);
    result.ebase = CP0(15, 1);
    result.dcache_callback = REG(0x9f00004cu);
    result.icache_callback = REG(0x9f000054u);
}

static int clean_caches(void)
{
    if (REG(0x9f00004cu) != 0x9fc0d330u || REG(0x9f000054u) != 0x9fc0d300u)
        return -95;
    sync_mem();
    ((void (*)(void))0x9fc0d330u)();
    ((void (*)(void))0x9fc0d300u)();
    sync_mem();
    return 0;
}

static int handoff(u32 length, u32 crc, u32 cookie)
{
    u32 observed;
    int err;
    if (cookie != COOKIE || !length || length > MAX_IMAGE ||
        length != verified_len || crc != verified_crc)
        return -22;
    err = crc_memory(length, &observed);
    if (err) return err;
    if (observed != crc) return -74;
    /* These exact callback pointers were read from this board's live BIOS table.
     * Refuse another preloader layout, rather than calling an arbitrary pointer.
     */
    if (REG(0x9f00004cu) != 0x9fc0d330u || REG(0x9f000054u) != 0x9fc0d300u)
        return -95;
    u32 context[5];
    for (u32 i = 0; i < 4; i++) context[i] = REG(0x9f002040u + i * 4);
    context[4] = 0x9f00045cu;
    if (text("BRX1 HANDOFF\r\n")) return -110;
    /* Same callback order as native uboot_bring_up; no CP0/TLB/PLL/DDR reset. */
    sync_mem();
    ((void (*)(void))0x9fc0d330u)();
    ((void (*)(void))0x9fc0d300u)();
    sync_mem();
    ((void (*)(u32))ENTRY)((u32)context);
    return -5;
}

int receiver_main(u32 mode, u32 length, u32 crc, u32 cookie)
{
    result.magic = 0x42525831u;
    result.count_start = count();
    result.received = 0;
    result.uart_lsr = 0;
    result.crc = 0;
    result.version = 2;
    result.timeout_reason = result.timer_hz = result.count_hz = 0;
    result.calibration_count = result.calibration_lx = 0;
    timer.elapsed = 0;
    snapshot();
    int ret = clock_init();
    if (ret) {
        verified_len = verified_crc = 0;
        goto out;
    }
    if (mode == 0) { verified_len = verified_crc = 0; ret = 0; }
    else if (mode == 1) {
        verified_len = verified_crc = 0;
        /* Evict dirty cached aliases BEFORE writing the image through KSEG1.
         * Otherwise the later native writeback could overwrite received bytes.
         */
        ret = clean_caches();
        if (!ret) ret = receive(length, crc);
    } else if (mode == 2) ret = handoff(length, crc, cookie);
    else ret = -22;
out:
    result.status = (u32)ret;
    result.count_end = count();
    result.elapsed_ticks_lo = (u32)timer.elapsed;
    result.elapsed_ticks_hi = (u32)(timer.elapsed >> 32);
    /* Do not print after a UART failure; return to the original CLI. */
    return ret;
}

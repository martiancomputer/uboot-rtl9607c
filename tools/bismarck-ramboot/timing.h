/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef BRX_TIMING_H
#define BRX_TIMING_H
/* Pure arithmetic, shared with host tests. LX is a 28-bit up-counter. */
#define BRX_TICK_MASK 0x0fffffffu
struct brx_time {
    unsigned int hz, last, unchanged;
    unsigned long long elapsed;
};
static int brx_advance(struct brx_time *t, unsigned int now)
{
    unsigned int delta = (now - t->last) & BRX_TICK_MASK;
    if (!delta) {
        if (++t->unchanged >= 1000000u) return -1;
    } else {
        if (delta > BRX_TICK_MASK / 2) return -1;
        t->unchanged = 0;
    }
    t->last = now;
    t->elapsed += delta;
    return 0;
}
static int brx_calibration_ok(unsigned int count_delta, unsigned int lx_delta,
                             unsigned int count_hz, unsigned int lx_hz)
{
    unsigned long long measured = (unsigned long long)count_delta * lx_hz;
    unsigned long long expected = (unsigned long long)lx_delta * count_hz;
    unsigned long long error = measured > expected ? measured - expected : expected - measured;
    /* Avoid a bare-metal libgcc ABI dependency and guard the multiplication. */
    return expected && error <= (~0ull) / 20 && error * 20 <= expected;
}
static int brx_deadline(const struct brx_time *t, unsigned int start)
{
    if (t->elapsed >= 180ull * t->hz) return 3;
    return ((t->last - start) & BRX_TICK_MASK) >= 2u * t->hz ? 1 : 0;
}
#endif

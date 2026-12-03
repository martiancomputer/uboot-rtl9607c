/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef RTL9607C_CLOCK_H
#define RTL9607C_CLOCK_H

/* GEN2 readback only. No PLL setters, voltage changes or clock defaults. */
static inline unsigned int rtl9607c_cpu_hz(unsigned int pll0,
					unsigned int pll3, unsigned int cmu)
{
	unsigned int mhz = (((pll0 >> 16) & 63) + 2) * 50, hz;

	if (mhz < 500 || mhz > 1400)
		return 0;
	hz = mhz * 1000000U;
	hz >>= (pll3 >> 18) & 1;
	if (cmu & 3)
		hz >>= (cmu >> 4) & 7;
	return hz;
}
#endif

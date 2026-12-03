// SPDX-License-Identifier: GPL-2.0+
#include <config.h>
#include <time.h>
#include <asm/io.h>
#include <rtl9607c_clock.h>

/* Works before gd/relocation. Changing the clock while executing U-Boot is
 * unsupported; this only reports the setting established by the preloader.
 */
unsigned int rtl9607c_timer_rate(void)
{
	return rtl9607c_cpu_hz(__raw_readl((void *)0xb8000200),
			       __raw_readl((void *)0xb800020c),
			       __raw_readl((void *)0xb8000380)) / 2;
}

ulong notrace get_tbclk(void)
{
	unsigned int hz = rtl9607c_timer_rate();

	/* Preserve recovery timing on an unrecognized register layout. The late
	 * board check reports this and disables automatic boot, rather than
	 * presenting uncalibrated operation as a validated configuration.
	 */
	return hz ? hz : CONFIG_SYS_MIPS_TIMER_FREQ;
}

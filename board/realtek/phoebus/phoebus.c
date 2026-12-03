// SPDX-License-Identifier: GPL-2.0+
#include <config.h>
#include <init.h>
#include <env.h>
#include <asm/global_data.h>

DECLARE_GLOBAL_DATA_PTR;

int dram_init(void)
{
	/* The stock preloader has already trained this board's DRAM. */
	gd->ram_size = CFG_SYS_SDRAM_SIZE;
	return 0;
}

#if CONFIG_IS_ENABLED(RTL9607C_STOCK_BOOT)
int rtl9607c_factory_env_policy(void);
unsigned int rtl9607c_timer_rate(void);

int board_late_init(void)
{
	int ret = rtl9607c_factory_env_policy();
	unsigned int rate = rtl9607c_timer_rate();

	if (!rate) {
		puts("Unrecognized CPU clock: timer uses factory fallback; automatic boot disabled\n");
		env_set("bootcmd", "echo Clock validation required before boot");
	} else {
		printf("CP0 Count rate: %u Hz (read-only PLL/CMU decode)\n", rate);
	}

	if (ret)
		puts("Factory environment policy failed; recovery console remains available\n");
	return 0;
}
#endif

// SPDX-License-Identifier: GPL-2.0+
#include <config.h>
#include <init.h>
#include <asm/global_data.h>

DECLARE_GLOBAL_DATA_PTR;

int dram_init(void)
{
	/* The stock preloader has already trained this board's DRAM. */
	gd->ram_size = CFG_SYS_SDRAM_SIZE;
	return 0;
}

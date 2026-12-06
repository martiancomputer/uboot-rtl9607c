/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __CONFIG_PHOEBUS_H
#define __CONFIG_PHOEBUS_H

#define CFG_SYS_BAUDRATE_TABLE \
	{ 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600 }

#define CFG_SYS_SDRAM_BASE	0x80000000
#define CFG_SYS_SDRAM_SIZE	0x10000000
#define CFG_SYS_INIT_SP_OFFSET	0x00400000

#ifdef CONFIG_RTL9607C_STOCK_BOOT
#ifdef CONFIG_RTL9607C_SCOPED_WRITE
#define RTL9607C_MTD_POLICY \
	"mtdparts=spinand:1M(boot),1M(env),51M(ubi_device)," \
	"51M(ubi_device_1),8M(userconfig),8M(tp_data),4M(paniclog),4M(defaults)"
#else
#define RTL9607C_MTD_POLICY \
	"mtdparts=spinand:1M(boot)ro,1M(env),51M(ubi_device)ro," \
	"51M(ubi_device_1)ro,8M(userconfig)ro,8M(tp_data)ro,4M(paniclog)ro,4M(defaults)ro"
#endif
#define CFG_EXTRA_ENV_SETTINGS \
	"tp_boot_idx=0\0" \
	"bootargs=console=ttyS0,115200\0" \
	"bootargs_base=console=ttyS0,115200\0" \
	"mtdids=nand0=spinand\0mtdparts=" RTL9607C_MTD_POLICY "\0" \
	"stdin=serial@b8002000\0stdout=serial@b8002000\0stderr=serial@b8002000\0"
#endif

#endif

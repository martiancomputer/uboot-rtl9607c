// SPDX-License-Identifier: GPL-2.0+
/* Read the stock environment and kernel; never execute stored boot scripts. */
#include <bootm.h>
#include <command.h>
#include <env.h>
#include <image.h>
#include <malloc.h>
#include <mtd.h>
#include <net.h>
#include <u-boot/crc.h>
#include <ubi_uboot.h>
#include <linux/mtd/mtd.h>
#include <linux/unaligned/be_byteshift.h>
/* UBI imports Linux's uncomplemented CRC macro. Stock env uses U-Boot CRC32. */
#undef crc32

#define STOCK_LOAD 0x84000000UL
#define STOCK_IMAGE_MAX 0x4000000UL
#define STOCK_MTDPARTS "mtdparts=spinand:1M(boot),1M(env),51M(ubi_device)," \
	"51M(ubi_device_1),8M(userconfig),8M(tp_data),4M(paniclog),4M(defaults)"

static int stock_load(int override, char *args, size_t capacity)
{
	struct legacy_img_hdr header;
	const char *index, *base, *partition, *test_mode;
	size_t size;
	int slot, ret;

	index = env_get("tp_boot_idx");
	base = env_get("bootargs");
	test_mode = env_get("test_mode");
	if (!test_mode)
		test_mode = "disable";
	if (!index || (strcmp(index, "0") && strcmp(index, "1")) || !base) {
		ret = -EINVAL;
		goto out;
	}
	slot = override < 0 ? index[0] - '0' : override;
	partition = slot ? "ubi_device_1" : "ubi_device";
	ret = snprintf(args, capacity, "%s ubi.mtd=%s root=31:9 "
		       "rootfs=squashfs test_mode=%s %s", base, partition,
		       test_mode, STOCK_MTDPARTS);
	if (ret < 0 || ret >= capacity) {
		ret = -E2BIG;
		goto out;
	}
	printf("Stock slot %d (%s); environment and NAND remain read-only\n", slot, partition);
	ret = ubi_part(partition, NULL);
	if (ret)
		goto out;
	ret = ubi_volume_read("kernel", &header, 0, sizeof(header));
	if (ret)
		goto out;
	if (!image_check_magic(&header) || !image_check_hcrc(&header) ||
	    image_get_os(&header) != IH_OS_LINUX || image_get_arch(&header) != IH_ARCH_MIPS ||
	    image_get_type(&header) != IH_TYPE_KERNEL ||
	    image_get_load(&header) < 0x80000000 || image_get_load(&header) >= 0x82000000 ||
	    image_get_ep(&header) < 0x80000000 || image_get_ep(&header) >= 0x82000000) {
		ret = -ENOEXEC;
		goto out;
	}
	size = image_get_data_size(&header);
	if (!size || size > STOCK_IMAGE_MAX - sizeof(header)) {
		ret = -EFBIG;
		goto out;
	}
	size += sizeof(header);
	ret = ubi_volume_read("kernel", (void *)STOCK_LOAD, 0, size);
	if (ret)
		goto out;
	if (memcmp(&header, (void *)STOCK_LOAD, sizeof(header))) {
		ret = -EBADMSG;
		goto out;
	}
	if (!image_check_dcrc((struct legacy_img_hdr *)STOCK_LOAD)) {
		ret = -EBADMSG;
		goto out;
	}
	printf("Stock kernel: %zu bytes, CRC verified, loaded at %08lx\n", size, STOCK_LOAD);
out:
	return ret;
}

static int do_stock_boot(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	struct bootm_info bmi;
	char args[2048];
	char *original;
	int slot = -1, ret;

	if (argc > 1) {
		if (strcmp(argv[1], "0") && strcmp(argv[1], "1"))
			return CMD_RET_USAGE;
		slot = argv[1][0] - '0';
	}
	ret = stock_load(slot, args, sizeof(args));
	if (ret) {
		printf("Stock kernel load failed: %d; no slot or environment was saved\n", ret);
		return CMD_RET_FAILURE;
	}
	if (!strcmp(argv[0], "stockload"))
		return CMD_RET_SUCCESS;
	original = env_get("bootargs") ? strdup(env_get("bootargs")) : NULL;
	if (env_get("bootargs") && !original)
		return CMD_RET_FAILURE;
	ret = env_set("bootargs", args);
	if (ret) {
		free(original);
		return CMD_RET_FAILURE;
	}
	bootm_init(&bmi);
	bmi.addr_img = "84000000";
	ret = bootm_run(&bmi);
	env_set("bootargs", original);
	free(original);
	return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(stockload, 2, 0, do_stock_boot, "read and validate the stock NAND kernel", "[0|1]");
U_BOOT_CMD(stockboot, 2, 0, do_stock_boot, "boot stock firmware without changing NAND", "[0|1]");

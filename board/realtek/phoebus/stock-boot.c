// SPDX-License-Identifier: GPL-2.0+
/* Read the stock environment and kernel; never execute stored boot scripts. */
#include <bootm.h>
#include <asm/global_data.h>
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

DECLARE_GLOBAL_DATA_PTR;

#define STOCK_LOAD 0x84000000UL
#define STOCK_IMAGE_MAX 0x4000000UL
/* Storage arguments belong to this layout, not a previous factory slot. */
static int single_bootargs(const char *base, char *output, size_t capacity)
{
	static const char *const replaced[] = {
		"ubi.mtd=", "ubi.fm_autoconvert=", "mtdparts=", "root=",
		"rootfstype=", "rootfs=", "init=", "rdinit=", "maintenance="
	};
	char *copy = strdup(base), *cursor, *token;
	size_t used = 0;
	if (!copy || !capacity) { free(copy); return -1; }
	output[0] = 0;
	cursor = copy;
	for (token = strsep(&cursor, " \t"); token;
	     token = strsep(&cursor, " \t")) {
		if (!*token) continue;
		bool skip = false;
		for (unsigned i = 0; i < sizeof(replaced) / sizeof(replaced[0]); i++)
			if (!strncmp(token, replaced[i], strlen(replaced[i]))) skip = true;
		if (skip) continue;
		int count = snprintf(output + used, capacity - used, "%s%s", used ? " " : "", token);
		if (count < 0 || (size_t)count >= capacity - used) { free(copy); return -1; }
		used += count;
	}
	free(copy);
	return 0;
}

/* Keep the Linux UART console at the baud selected in this U-Boot session. */
static int console_bootargs(const char *base, char *output, size_t capacity,
			    unsigned int baud)
{
	char *copy = strdup(base), *cursor, *token;
	size_t used = 0;
	int count;

	if (!copy || !capacity) {
		free(copy);
		return -E2BIG;
	}
	output[0] = 0;
	cursor = copy;
	for (token = strsep(&cursor, " \t"); token;
	     token = strsep(&cursor, " \t")) {
		if (!*token || !strcmp(token, "console=ttyS0") ||
		    !strncmp(token, "console=ttyS0,", 14))
			continue;
		count = snprintf(output + used, capacity - used, "%s%s",
				 used ? " " : "", token);
		if (count < 0 || (size_t)count >= capacity - used) {
			free(copy);
			return -E2BIG;
		}
		used += count;
	}
	free(copy);
	count = snprintf(output + used, capacity - used, "%sconsole=ttyS0,%u",
			 used ? " " : "", baud ? baud : 115200);
	return count < 0 || (size_t)count >= capacity - used ? -E2BIG : 0;
}

static int stock_load(int override, char *args, size_t capacity)
{
	struct legacy_img_hdr header;
	char console_args[1536];
	const char *index, *base, *partition, *test_mode, *parts, *selected;
	size_t size;
	int slot, ret;

	index = env_get("tp_boot_idx");
	base = env_get("bootargs");
	test_mode = env_get("test_mode");
	if (!test_mode)
		test_mode = "disable";
	parts = env_get("mtdparts");
	selected = env_get("boot_partition");
	if (!base || !parts || strncmp(parts, "mtdparts=", 9) ||
	    strlen(parts) >= 512 || strpbrk(parts, " \t\r\n")) {
		ret = -EINVAL;
		goto out;
	}
	ret = console_bootargs(base, console_args, sizeof(console_args), gd->baudrate);
	if (ret)
		goto out;
	base = console_args;
	if (selected && override < 0) {
		if (!*selected || strlen(selected) >= 64 ||
		    strspn(selected, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(selected)) {
			ret = -EINVAL;
			goto out;
		}
		slot = -1;
		partition = selected;
		char clean[1536];

		if (single_bootargs(base, clean, sizeof(clean))) {
			ret = -E2BIG;
			goto out;
		}
		ret = snprintf(args, capacity,
			       "%s ubi.mtd=%s ubi.fm_autoconvert=1 rdinit=/init %s",
			       clean, partition, parts);
	} else {
		if (override < 0 && (!index || (strcmp(index, "0") && strcmp(index, "1")))) {
			ret = -EINVAL;
			goto out;
		}
		slot = override < 0 ? index[0] - '0' : override;
		partition = slot ? "ubi_device_1" : "ubi_device";
		ret = snprintf(args, capacity, "%s ubi.mtd=%s root=31:9 "
			       "rootfs=squashfs test_mode=%s %s", base, partition,
			       test_mode, parts);
	}
	if (ret < 0 || ret >= capacity) {
		ret = -E2BIG;
		goto out;
	}
	if (slot < 0)
		printf("Configured system (%s): loading kernel volume\n", partition);
	else
		printf("Stock slot %d (%s); environment and NAND remain read-only\n", slot, partition);
	if (slot < 0) {
		struct mtd_info *mtd;

		ret = mtd_probe_devices();
		if (ret)
			goto out;
		mtd = get_mtd_device_nm(partition);
		if (IS_ERR_OR_NULL(mtd)) {
			ret = -ENODEV;
			goto out;
		}
		bool valid = mtd->parent && !mtd->parent->parent &&
			     !strcmp(mtd->parent->name, "spinand") &&
			     mtd->offset >= 0x200000 && mtd->offset < 0x8000000 &&
			     mtd->size && mtd->size <= 0x8000000 - mtd->offset;

		put_mtd_device(mtd);
		if (!valid) {
			ret = -EINVAL;
			goto out;
		}
	}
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

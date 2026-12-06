// SPDX-License-Identifier: GPL-2.0+
/* Board policy applied AFTER upstream env/mtd.c import, before console setup. */
#include <env.h>
#include <env_internal.h>
#include <event.h>
#include <search.h>
#include <linux/kernel.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/string.h>
#include <config.h>

/* Parse against the board geometry without registering or deleting anything. */
static bool valid_partition_map(const char *map)
{
	static const char device[] = "mtdparts=spinand:";
	struct mtd_info geometry = {
		.size = 0x8000000,
		.writesize = 2048,
	};
	struct mtd_partition *parts;
	const char *text;
	size_t len;
	u64 end = 0;
	int count;
	bool valid = false;

	if (!map || strncmp(map, device, sizeof(device) - 1))
		return false;
	len = strlen(map);
	if (len >= 512 || map[len - 1] == ',' || strpbrk(map, "; \t\r\n"))
		return false;
	text = map + sizeof(device) - 1;
	if (!*text || mtd_parse_partitions(&geometry, &text, &parts, &count))
		return false;
	if (*text || count < 3 || strcmp(parts[0].name, "boot") ||
	    parts[0].offset != 0 || parts[0].size != 0x100000 ||
	    strcmp(parts[1].name, "env") ||
	    parts[1].offset != 0x100000 || parts[1].size != 0x100000 ||
	    (parts[1].mask_flags & MTD_WRITEABLE))
		goto out;

	for (int i = 0; i < count; i++) {
		/* This board requires eraseblock-aligned, ordered partitions. */
		if ((parts[i].offset | parts[i].size) & (0x20000 - 1) ||
		    parts[i].offset < end || parts[i].offset >= geometry.size ||
		    parts[i].size > geometry.size - parts[i].offset)
			goto out;
		for (int j = 0; j < i; j++)
			if (!strcmp(parts[i].name, parts[j].name))
				goto out;
		end = parts[i].offset + parts[i].size;
	}
	valid = true;
out:
	mtd_free_parsed_partitions(parts, count);
	return valid;
}

int rtl9607c_factory_env_policy(void)
{
	static const char * const obsolete[] = {
		"burnflash", "upb", "upk0", "upk1", "upuc", "tryanother",
		"tryprocess", "checkandsetflag", "process0", "setbootargs",
		"setmoreargs", "setubmtd0", "setubmtd1", "ubipart", "preboot"
	};
	static char * const modern[] = { "bootcmd", "bootdelay" };
	static const char * const console[] = { "stdin", "stdout", "stderr" };
	unsigned int i;
	int ret;

	/* Restore compiled callback/flag bindings before forcing board policy.
	 * These metadata variables are absent from the verified factory image.
	 */
	if (env_get(".callbacks") && hdelete_r(".callbacks", &env_htab, H_FORCE))
		goto fallback;
	if (env_get(".flags") && hdelete_r(".flags", &env_htab, H_FORCE))
		goto fallback;
	for (i = 0; i < ARRAY_SIZE(obsolete); i++) {
		if (env_get(obsolete[i]) && hdelete_r(obsolete[i], &env_htab, H_FORCE))
			goto fallback;
	}
	/* Preserve ordinary factory/user variables, including network values,
	 * slot selector, kernel bootargs and legacy bootloader_crc as data.
	 */
	ret = env_set_default_vars(ARRAY_SIZE(modern), modern, H_FORCE);
	if (!ret)
		goto fallback;
	for (i = 0; i < ARRAY_SIZE(console); i++) {
		const char *value = env_get(console[i]);

		if (!value || !strcmp(value, "serial") || !strcmp(value, "serial0") ||
		    !strcmp(value, "ttyS0")) {
			ret = env_set(console[i], "serial@b8002000");
			if (ret)
				goto fallback;
		}
	}
	if (env_get("ethact") && !strncmp(env_get("ethact"), "LUNA GMAC", 9))
		env_set("ethact", "ethernet@b8012000");
	/*
	 * The stock table is the recovery default. Preserve the operator's
	 * map when it keeps the boot and environment partitions at fixed
	 * offsets. The environment backend checks the resolved range too.
	 */
	if (env_set("mtdids", "nand0=spinand"))
		goto fallback;
	const char *parts = env_get("mtdparts");
	if (!valid_partition_map(parts)) {
		printf("Invalid saved NAND partition map; using recovery map in RAM and stopping autoboot\n");
		if (env_set("mtdparts", RTL9607C_MTD_POLICY) ||
		    env_set("bootdelay", "-1"))
			goto fallback;
	}
	return 0;
fallback:
	env_set_default("factory environment policy rejected incompatible metadata", 0);
	return 0;
}

EVENT_SPY_SIMPLE(EVT_SETTINGS_R, rtl9607c_factory_env_policy);

// SPDX-License-Identifier: GPL-2.0+
/* Board policy applied AFTER upstream env/mtd.c import, before console setup. */
#include <env.h>
#include <env_internal.h>
#include <event.h>
#include <search.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <config.h>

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
	static const char prefix[] = "mtdparts=spinand:1M(boot),1M(env),";
	static const char ro_prefix[] = "mtdparts=spinand:1M(boot)ro,1M(env),";
	if (env_set("mtdids", "nand0=spinand"))
		goto fallback;
	const char *parts = env_get("mtdparts");
	if ((!parts || strlen(parts) >= 512 ||
	     (strncmp(parts, prefix, sizeof(prefix) - 1) &&
	      strncmp(parts, ro_prefix, sizeof(ro_prefix) - 1))) &&
	    env_set("mtdparts", RTL9607C_MTD_POLICY))
		goto fallback;
	return 0;
fallback:
	env_set_default("factory environment policy rejected incompatible metadata", 0);
	return 0;
}

EVENT_SPY_SIMPLE(EVT_SETTINGS_R, rtl9607c_factory_env_policy);

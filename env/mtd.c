// SPDX-License-Identifier: GPL-2.0+
/*
 *  Author: Christian Marangi <ansuelsmth@gmail.com>
 */
#include <env_internal.h>
#include <errno.h>
#include <malloc.h>
#include <mtd.h>
#include <asm/cache.h>
#include <asm/global_data.h>
#include <linux/mtd/mtd.h>
#include <u-boot/crc.h>

DECLARE_GLOBAL_DATA_PTR;

/* Every offset below is relative to the configured MTD device/partition. */
static int setup_mtd_device(struct mtd_info **mtd_env)
{
	struct mtd_info *mtd;
	int ret;

	*mtd_env = NULL;
	ret = mtd_probe_devices();
	if (ret)
		return ret;
	mtd = get_mtd_device_nm(CONFIG_ENV_MTD_DEV);
	if (IS_ERR_OR_NULL(mtd))
		return mtd ? PTR_ERR(mtd) : -ENODEV;
	/* The board's saved runtime map cannot redirect an environment write. */
	if (IS_ENABLED(CONFIG_TARGET_PHOEBUS_RAM) &&
	    (!mtd->parent || mtd->parent->parent ||
	     strcmp(mtd->parent->name, "spinand") ||
	     mtd->offset != 0x100000 || mtd->size != 0x100000)) {
		put_mtd_device(mtd);
		return -EINVAL;
	}
	*mtd_env = mtd;
	return 0;
}

struct env_mtd_layout {
	loff_t *blocks;
	size_t span;
	size_t count;
};

static int env_mtd_layout(struct mtd_info *mtd, struct env_mtd_layout *map)
{
	u64 span, pos;
	size_t found = 0;
	int ret;

	memset(map, 0, sizeof(*map));
	if (!mtd->writesize || !mtd->erasesize ||
	    mtd->erasesize % mtd->writesize ||
	    CONFIG_ENV_OFFSET % mtd->erasesize || !CONFIG_ENV_SIZE)
		return -EINVAL;
	span = DIV_ROUND_UP_ULL((u64)CONFIG_ENV_SIZE, mtd->erasesize) * mtd->erasesize;
	if ((u64)CONFIG_ENV_OFFSET > mtd->size ||
	    span > mtd->size - CONFIG_ENV_OFFSET || span > SIZE_MAX)
		return -ENOSPC;
	map->span = span;
	map->count = span / mtd->erasesize;
	if (map->count > SIZE_MAX / sizeof(*map->blocks))
		return -EOVERFLOW;
	map->blocks = calloc(map->count, sizeof(*map->blocks));
	if (!map->blocks)
		return -ENOMEM;
	/* Preflight the complete mapping before any erase/program operation. */
	for (pos = CONFIG_ENV_OFFSET; found < map->count &&
	     pos <= mtd->size - mtd->erasesize; pos += mtd->erasesize) {
		ret = mtd_block_isbad(mtd, pos);
		if (ret < 0)
			goto fail;
		if (!ret)
			map->blocks[found++] = pos;
	}
	if (found == map->count)
		return 0;
	ret = -ENOSPC;
fail:
	free(map->blocks);
	map->blocks = NULL;
	return ret;
}

static int env_mtd_read(struct mtd_info *mtd, const struct env_mtd_layout *map,
			size_t logical, size_t len, void *data)
{
	u8 *p = data;

	if (logical > map->span || len > map->span - logical)
		return -EINVAL;
	while (len) {
		size_t block = logical / mtd->erasesize;
		size_t within = logical % mtd->erasesize;
		size_t got = 0;
		size_t chunk = min_t(size_t, len, mtd->writesize);
		int ret;

		chunk = min_t(size_t, chunk, mtd->erasesize - within);
		ret = mtd_read(mtd, map->blocks[block] + within, chunk, &got, p);
		if (ret && !mtd_is_bitflip(ret))
			return ret < 0 ? ret : -EIO;
		if (!got || got > chunk)
			return -EIO;
		/* Positive short reads advance safely; a zero read never loops. */
		p += got;
		logical += got;
		len -= got;
	}
	return 0;
}

static int env_mtd_store(struct mtd_info *mtd, const struct env_mtd_layout *map,
			 const u8 *data)
{
	size_t i, logical = 0;

	if (!(mtd->flags & MTD_WRITEABLE))
		return -EROFS;
	for (i = 0; i < map->count; i++) {
		struct erase_info ei = { .mtd = mtd, .addr = map->blocks[i],
					 .len = mtd->erasesize };
		size_t within;
		int ret = mtd_erase(mtd, &ei);

		if (ret)
			return ret;
		if (!data)
			continue;
		for (within = 0; within < mtd->erasesize; within += mtd->writesize) {
			size_t wrote = 0;

			ret = mtd_write(mtd, map->blocks[i] + within, mtd->writesize,
					&wrote, data + logical);
			if (ret || wrote != mtd->writesize)
				return ret ? ret : -EIO;
			logical += wrote;
		}
	}
	return 0;
}

static int env_mtd_save(void)
{
	struct mtd_info *mtd = NULL;
	struct env_mtd_layout map = { };
	u8 *buf = NULL, *check = NULL;
	size_t off;
	int ret = setup_mtd_device(&mtd);

	if (ret)
		goto out;
	if (!(mtd->flags & MTD_WRITEABLE)) {
		ret = -EROFS;
		goto out;
	}
	ret = env_mtd_layout(mtd, &map);
	if (ret)
		goto out;
	/* env_t can be 1 MiB: never allocate it on the bootloader stack. */
	buf = memalign(ARCH_DMA_MINALIGN, map.span);
	check = memalign(ARCH_DMA_MINALIGN, mtd->writesize);
	if (!buf || !check) {
		ret = -ENOMEM;
		goto out;
	}
	memset(buf, 0xff, map.span);
	if (map.span > CONFIG_ENV_SIZE) {
		ret = env_mtd_read(mtd, &map, 0, map.span, buf);
		if (ret)
			goto out;
	}
	ret = env_export((env_t *)buf);
	if (ret)
		goto out;
	ret = env_mtd_store(mtd, &map, buf);
	if (ret)
		goto out;
	for (off = 0; off < map.span; off += mtd->writesize) {
		ret = env_mtd_read(mtd, &map, off, mtd->writesize, check);
		if (ret)
			goto out;
		if (memcmp(check, buf + off, mtd->writesize)) {
			ret = -EIO;
			goto out;
		}
	}
out:
	free(check);
	free(buf);
	free(map.blocks);
	if (mtd)
		put_mtd_device(mtd);
	return ret;
}

static int env_mtd_load(void)
{
	struct mtd_info *mtd = NULL;
	struct env_mtd_layout map = { };
	u8 *buf = NULL;
	int ret = setup_mtd_device(&mtd);

	if (ret)
		goto fallback;
	ret = env_mtd_layout(mtd, &map);
	if (ret)
		goto fallback;
	buf = memalign(ARCH_DMA_MINALIGN, CONFIG_ENV_SIZE);
	if (!buf) {
		ret = -ENOMEM;
		goto fallback;
	}
	ret = env_mtd_read(mtd, &map, 0, CONFIG_ENV_SIZE, buf);
	if (ret)
		goto fallback;
	ret = env_import((char *)buf, 1, H_EXTERNAL);
	if (!ret)
		gd->env_valid = ENV_VALID;
	else
		gd->env_valid = ENV_INVALID;
	goto out;
fallback:
	gd->env_valid = ENV_INVALID;
	env_set_default("MTD environment unavailable or unreadable", 0);
out:
	free(buf);
	free(map.blocks);
	if (mtd)
		put_mtd_device(mtd);
	return ret;
}

static int env_mtd_erase(void)
{
	struct mtd_info *mtd = NULL;
	struct env_mtd_layout map = { };
	u8 *buf = NULL;
	int ret = setup_mtd_device(&mtd);

	if (ret)
		goto out;
	if (!(mtd->flags & MTD_WRITEABLE)) {
		ret = -EROFS;
		goto out;
	}
	ret = env_mtd_layout(mtd, &map);
	if (ret)
		goto out;
	if (map.span > CONFIG_ENV_SIZE) {
		buf = memalign(ARCH_DMA_MINALIGN, map.span);
		if (!buf) {
			ret = -ENOMEM;
			goto out;
		}
		ret = env_mtd_read(mtd, &map, 0, map.span, buf);
		if (ret)
			goto out;
		memset(buf, 0xff, CONFIG_ENV_SIZE);
	}
	ret = env_mtd_store(mtd, &map, buf);
out:
	free(buf);
	free(map.blocks);
	if (mtd)
		put_mtd_device(mtd);
	return ret;
}

__weak void *env_mtd_get_env_addr(void)
{
	return (void *)CONFIG_ENV_ADDR;
}

/*
 * Check if Environment on CONFIG_ENV_ADDR is valid.
 */
static int env_mtd_init_addr(void)
{
	env_t *env_ptr = (env_t *)env_mtd_get_env_addr();

	if (!env_ptr)
		return -ENOENT;

	if (crc32(0, env_ptr->data, ENV_SIZE) == env_ptr->crc) {
		gd->env_addr = (ulong)&env_ptr->data;
		gd->env_valid = ENV_VALID;
	} else {
		gd->env_valid = ENV_INVALID;
	}

	return 0;
}

static int env_mtd_init(void)
{
	int ret;

	ret = env_mtd_init_addr();
	if (ret != -ENOENT)
		return ret;

	/*
	 * return here -ENOENT, so env_init()
	 * can set the init bit and later if no
	 * other Environment storage is defined
	 * can set the default environment
	 */
	return -ENOENT;
}

U_BOOT_ENV_LOCATION(mtd) = {
	.location	= ENVL_MTD,
	ENV_NAME("MTD")
	.load		= env_mtd_load,
	.save		= ENV_SAVE_PTR(env_mtd_save),
	.erase		= ENV_ERASE_PTR(env_mtd_erase),
	.init		= env_mtd_init,
};

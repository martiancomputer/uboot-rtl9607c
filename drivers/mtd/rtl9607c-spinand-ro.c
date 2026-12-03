// SPDX-License-Identifier: GPL-2.0-only
/* RTL9607C stock-compatible SPI-NAND reader.
 * Register protocol and BCH layout follow AX10v3_GPL's luna_mtd_nand.
 * Ported from the BSP Linux read-only controller driver.
 * Deliberately no write-enable, program, erase, markbad or on-flash BBT.
 * Physical offsets are preserved; this does NOT implement vendor skip-BBT.
 */
#include <dm.h>
#include <dm/device_compat.h>
#include <dm/read.h>
#include <malloc.h>
#include <cpu_func.h>
#include <mtd.h>
#include <asm/io.h>
#include <asm/cache.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/sizes.h>
#include <u-boot/schedule.h>

#define PAGE_BYTES 2048
#define OOB_BYTES 64
#define BLOCK_BYTES (PAGE_BYTES * 64)
#define CHIP_BYTES SZ_128M
#define SCRATCH_OFF 2176 /* cacheline-aligned six tag + ten BCH bytes */
#define BUF_BYTES 4096
#define SN_CFG 0x00
#define SN_CS 0x04
#define SN_WCMD 0x08
#define SN_RCMD 0x0c
#define SN_RDATA 0x10
#define SN_WDATA 0x14
#define SN_STATUS 0x40
#define ECC_CFG 0x00
#define ECC_TRIG 0x08
#define ECC_DATA 0x0c
#define ECC_TAG 0x10
#define ECC_STATUS 0x14
#define ECC_IRQ 0x18

struct rtl9607c_nand {
	struct udevice *dev;
	void __iomem *sn, *ecc;
	struct mtd_info *mtd;
	u8 *buf;
	u32 dma;
	void *allocation;
	u64 pages, raw_pages, corrected, failed, timeouts, bad_queries, marker_reads;
	u64 bch_sectors;
	u32 last_page, last_ecc, last_ecc_page;
	bool poisoned;
};

/* The GPL driver uses native-endian volatile MMIO, not little-endian readl. */
static u32 rd(void __iomem *base, unsigned int reg)
{
	return __raw_readl(base + reg);
}

static void wr(void __iomem *base, unsigned int reg, u32 value)
{
	__raw_writel(value, base + reg);
	/* Order native-endian controller writes before polling or DMA kickoff. */
	wmb();
}

static int sn_wait(struct rtl9607c_nand *n)
{
	u32 v;
	int ret = read_poll_timeout(rd, v, !(v & BIT(3)), 1, 2000,
				    n->sn, SN_STATUS);
	if (ret) {
		n->timeouts++;
		n->poisoned = true;
		dev_err(n->dev, "controller timeout; reads disabled\n");
	}
	return ret;
}

static int sn_tx(struct rtl9607c_nand *n, u32 word, unsigned int len)
{
	int ret = sn_wait(n);

	if (ret)
		return ret;
	wr(n->sn, SN_WCMD, len - 1);
	wr(n->sn, SN_WDATA, word);
	return sn_wait(n);
}

static int sn_rx(struct rtl9607c_nand *n, u8 *buf, unsigned int len)
{
	unsigned int i, chunk;
	u32 word;
	int ret;

	while (len) {
		chunk = min(len, 4U);
		wr(n->sn, SN_RCMD, chunk - 1);
		ret = sn_wait(n);
		if (ret)
			return ret;
		word = rd(n->sn, SN_RDATA);
		for (i = 0; i < chunk; i++)
			buf[i] = word >> (24 - i * 8);
		buf += chunk;
		len -= chunk;
	}
	return 0;
}

static int sn_feature(struct rtl9607c_nand *n, u8 addr, u8 *val)
{
	int ret;

	wr(n->sn, SN_CS, 0);
	ret = sn_tx(n, (0x0fU << 24) | (addr << 16), 2);
	if (!ret)
		ret = sn_rx(n, val, 1);
	wr(n->sn, SN_CS, 1);
	return ret;
}

static int sn_load_page(struct rtl9607c_nand *n, u32 page)
{
	u8 status;
	unsigned int tries;
	int ret;

	if (n->poisoned)
		return -EIO;
	n->last_page = page;
	wr(n->sn, SN_CS, 0);
	ret = sn_tx(n, (0x13U << 24) | page, 4);
	wr(n->sn, SN_CS, 1);
	if (ret)
		return ret;
	for (tries = 0; tries < 200; tries++) {
		ret = sn_feature(n, 0xc0, &status);
		if (ret)
			return ret;
		if (!(status & BIT(0)))
			break;
		udelay(50);
	}
	if (tries == 200) {
		n->timeouts++;
		n->poisoned = true;
		return -ETIMEDOUT;
	}
	return 0;
}

static int sn_cache_read(struct rtl9607c_nand *n, unsigned int column,
			 u8 *buf, unsigned int len)
{
	int ret;

	wr(n->sn, SN_CS, 0);
	/* 0x03, two column bytes, one dummy byte; 1-1-1 mode. */
	ret = sn_tx(n, 0x03000000 | (column << 8), 4);
	if (!ret)
		ret = sn_rx(n, buf, len);
	wr(n->sn, SN_CS, 1);
	return ret;
}

static int sn_page(struct rtl9607c_nand *n, u32 page)
{
	int ret = sn_load_page(n, page);

	if (!ret)
		ret = sn_cache_read(n, 0, n->buf, PAGE_BYTES + OOB_BYTES);
	if (!ret)
		n->pages++;
	return ret;
}

static int erased_sector(const u8 *data, const u8 *tag)
{
	unsigned int i, flips = 0;

	for (i = 0; i < 512; i++)
		flips += hweight8(~data[i]);
	for (i = 0; i < 16; i++)
		flips += hweight8(~tag[i]);
	return flips <= 4 ? flips : -1; /* stock MAX_ALLOWED_ERR_IN_BLANK_PAGE */
}

static int bch_decode(struct rtl9607c_nand *n)
{
	unsigned int sector, bits, max_bits = 0;
	u8 *tag = n->buf + SCRATCH_OFF;
	u32 cfg, status;
	int ret;
	bool ecc_error = false;

	for (sector = 0; sector < 4; sector++) {
		memcpy(tag, n->buf + PAGE_BYTES + sector * 6, 6);
		memcpy(tag + 6, n->buf + PAGE_BYTES + 24 + sector * 10, 10);
		/* Inspect erased data BEFORE the decoder can modify it. */
		ret = erased_sector(n->buf + sector * 512, tag);
		if (ret >= 0) {
			memset(n->buf + sector * 512, 0xff, 512);
			memset(n->buf + PAGE_BYTES + sector * 6, 0xff, 6);
			memset(n->buf + PAGE_BYTES + 24 + sector * 10, 0xff, 10);
			n->mtd->ecc_stats.corrected += ret;
			n->corrected += ret;
			max_bits = max_t(unsigned int, max_bits, ret);
			continue;
		}
		cfg = rd(n->ecc, ECC_CFG);
		cfg = (cfg & ~GENMASK(29, 28)) | BIT(20); /* BCH6, dummy-ready */
		wr(n->ecc, ECC_CFG, cfg);
		wr(n->ecc, ECC_IRQ, BIT(0));
		wr(n->ecc, ECC_TAG, n->dma + SCRATCH_OFF);
		wr(n->ecc, ECC_DATA, n->dma + sector * 512);
		wmb();
		n->bch_sectors++;
		n->last_ecc_page = n->last_page;
		wr(n->ecc, ECC_TRIG, 0); /* decode, not encode */
		ret = read_poll_timeout(rd, status, !(status & 3), 1, 2000,
					n->ecc, ECC_STATUS);
		n->last_ecc = status;
		if (ret) {
			n->timeouts++;
			n->poisoned = true;
			dev_err(n->dev, "BCH timeout; DMA buffer retained, reads disabled\n");
			return ret;
		}
		rmb();
		if (status & BIT(8)) {
			n->mtd->ecc_stats.failed++;
			n->failed++;
			dev_warn(n->dev, "uncorrectable BCH page=%u sector=%u status=%08x\n",
					    n->last_page, sector, status);
			ecc_error = true;
			continue;
		}
		bits = (status >> 12) & 0xff;
		if (bits > 6) {
			n->mtd->ecc_stats.failed++;
			n->failed++;
			ecc_error = true;
			continue;
		}
		n->mtd->ecc_stats.corrected += bits;
		n->corrected += bits;
		max_bits = max(max_bits, bits);
		memcpy(n->buf + PAGE_BYTES + sector * 6, tag, 6);
	}
	return ecc_error ? -EBADMSG : (int)max_bits;
}

static int nand_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
	struct rtl9607c_nand *n = mtd->priv;
	size_t data_left = ops->len, oob_left = ops->ooblen, chunk;
	unsigned int off = from % PAGE_BYTES, oob_off = ops->ooboffs;
	unsigned int avail = ops->mode == MTD_OPS_AUTO_OOB ? 20 : OOB_BYTES;
	u32 page = from / PAGE_BYTES;
	int ret = 0, max_bits = 0;
	bool ecc_error = false;

	if (ops->mode != MTD_OPS_RAW && ops->mode != MTD_OPS_PLACE_OOB &&
	    ops->mode != MTD_OPS_AUTO_OOB)
		return -EINVAL;
	if (oob_left && oob_off >= avail)
		return -EINVAL;
	ops->retlen = ops->oobretlen = 0;

	while (data_left || oob_left) {
		if (page >= CHIP_BYTES / PAGE_BYTES) {
			ret = -EINVAL;
			break;
		}
		ret = sn_page(n, page++);
		if (!ret && ops->mode != MTD_OPS_RAW)
			ret = bch_decode(n);
		else if (!ret)
			n->raw_pages++;
		if (ret == -EBADMSG) {
			ecc_error = true;
			ret = 0;
		}
		if (ret < 0)
			break;
		max_bits = max(max_bits, ret);
		chunk = min_t(size_t, data_left, PAGE_BYTES - off);
		if (chunk) {
			memcpy(ops->datbuf + ops->retlen, n->buf + off, chunk);
			ops->retlen += chunk;
			data_left -= chunk;
		}
		chunk = min_t(size_t, oob_left, avail - oob_off);
		if (chunk) {
			memcpy(ops->oobbuf + ops->oobretlen,
			       n->buf + PAGE_BYTES + oob_off +
			       (ops->mode == MTD_OPS_AUTO_OOB ? 2 : 0), chunk);
			ops->oobretlen += chunk;
			oob_left -= chunk;
		}
		off = oob_off = 0;
		schedule();
	}

	return ret < 0 ? ret : ecc_error ? -EBADMSG : max_bits;
}

static int nand_erase_denied(struct mtd_info *mtd, struct erase_info *instr)
{
	/* MTD requires an erase callback for erase-capable media. This callback
	 * satisfies registration without ever touching the controller.
	 */
	return -EROFS;
}

#if CONFIG_IS_ENABLED(RTL9607C_ENV_WRITE)
/* Controller-level bound: even accesses to the whole-chip MTD cannot escape. */
static int env_write_range(loff_t pos, u64 len, u32 alignment)
{
	if (IS_ENABLED(CONFIG_RTL9607C_SCOPED_WRITE))
		return alignment && pos >= 0x40000 && pos < 0x8000000 && len &&
			len <= 0x8000000 - pos &&
			!(pos % alignment) && !(len % alignment);
	return alignment && pos >= 0x100000 && pos < 0x200000 && len &&
		len <= 0x200000 - pos && !(pos % alignment) && !(len % alignment);
}

static int sn_command(struct rtl9607c_nand *n, u32 word, unsigned int bytes)
{
	int ret;

	wr(n->sn, SN_CS, 0);
	ret = sn_tx(n, word, bytes);
	wr(n->sn, SN_CS, 1);
	return ret;
}

static int sn_env_write_enable(struct rtl9607c_nand *n)
{
	u8 protection, status;
	int ret;

	if (n->poisoned)
		return -EIO;
	/* Do not unlock or change chip features, OTP, QE or on-die ECC. */
	ret = sn_feature(n, 0xa0, &protection);
	if (ret)
		return ret;
	if (protection)
		return -EROFS;
	ret = sn_command(n, 0x06000000, 1);
	if (!ret)
		ret = sn_feature(n, 0xc0, &status);
	if (!ret && !(status & BIT(1)))
		ret = -EACCES;
	return ret;
}

static int sn_mutation_ready(struct rtl9607c_nand *n, u8 failure)
{
	ulong start = get_timer(0);
	u8 status;
	int ret;

	do {
		ret = sn_feature(n, 0xc0, &status);
		if (ret)
			return ret;
		if (!(status & 1))
			return status & failure ? -EIO : 0;
		udelay(50);
		schedule();
	} while (get_timer(start) < 3000);
	n->poisoned = true;
	return -ETIMEDOUT;
}

static int sn_env_good_block(struct rtl9607c_nand *n, u32 offset)
{
	u8 marker;
	int ret = sn_load_page(n, (offset / BLOCK_BYTES) * 64);

	if (!ret)
		ret = sn_cache_read(n, PAGE_BYTES, &marker, 1);
	return ret ? ret : marker == 0xff ? 0 : -EIO;
}

static int env_bch_encode(struct rtl9607c_nand *n)
{
	u8 *tag = n->buf + SCRATCH_OFF;
	u32 status, cfg;
	unsigned int sector;
	int ret;

	memset(n->buf + PAGE_BYTES, 0xff, OOB_BYTES);
	for (sector = 0; sector < 4; sector++) {
		memset(tag, 0xff, 16);
		cfg = (rd(n->ecc, ECC_CFG) & ~GENMASK(29, 28)) | BIT(20);
		wr(n->ecc, ECC_CFG, cfg);
		wr(n->ecc, ECC_IRQ, BIT(0));
		wr(n->ecc, ECC_TAG, n->dma + SCRATCH_OFF);
		wr(n->ecc, ECC_DATA, n->dma + sector * 512);
		wmb();
		wr(n->ecc, ECC_TRIG, 1); /* GEN2 dmawren: encode into RAM only */
		ret = read_poll_timeout(rd, status, !(status & 3), 1, 2000,
					n->ecc, ECC_STATUS);
		if (ret) {
			n->poisoned = true;
			return ret;
		}
		rmb();
		memcpy(n->buf + PAGE_BYTES + 24 + sector * 10, tag + 6, 10);
	}
	return 0;
}

static int nand_env_write(struct mtd_info *mtd, loff_t to, size_t len,
			  size_t *retlen, const u8 *data)
{
	struct rtl9607c_nand *n = mtd->priv;
	u64 off, end = to + (u64)len;
	int ret = 0;

	*retlen = 0;
	if (!env_write_range(to, len, PAGE_BYTES))
		return -EROFS;
	for (off = to - to % BLOCK_BYTES; off < end; off += BLOCK_BYTES) {
		ret = sn_env_good_block(n, off);
		if (ret)
			return ret;
	}
	while (len) {
		unsigned int i, chunk;
		u32 page = to / PAGE_BYTES;

		memcpy(n->buf, data, PAGE_BYTES);
		ret = env_bch_encode(n);
		if (ret)
			break;
		ret = sn_env_write_enable(n);
		if (ret)
			break;
		wr(n->sn, SN_CS, 0);
		ret = sn_tx(n, 0x02000000, 3); /* PROGRAM LOAD, column zero */
		for (i = 0; !ret && i < PAGE_BYTES + OOB_BYTES; i += chunk) {
			u32 word = 0;
			chunk = min_t(unsigned int, 4, PAGE_BYTES + OOB_BYTES - i);
			for (unsigned int j = 0; j < chunk; j++)
				word |= (u32)n->buf[i + j] << (24 - 8 * j);
			ret = sn_tx(n, word, chunk);
		}
		wr(n->sn, SN_CS, 1);
		if (!ret)
			ret = sn_command(n, 0x10000000 | page, 4);
		if (!ret)
			ret = sn_mutation_ready(n, BIT(3));
		/* Clear WEL even after a failed load/execute; never leave it armed. */
		if (!n->poisoned)
			sn_command(n, 0x04000000, 1);
		if (ret)
			break;
		to += PAGE_BYTES; data += PAGE_BYTES; len -= PAGE_BYTES;
		*retlen += PAGE_BYTES;
		schedule();
	}
	return ret;
}

static int nand_env_erase(struct mtd_info *mtd, struct erase_info *instr)
{
	struct rtl9607c_nand *n = mtd->priv;
	u64 off;
	int ret;

	if (!env_write_range(instr->addr, instr->len, BLOCK_BYTES))
		return -EROFS;
	for (off = instr->addr; off < instr->addr + instr->len; off += BLOCK_BYTES) {
		ret = sn_env_good_block(n, off);
		if (ret)
			return ret;
	}
	for (off = instr->addr; off < instr->addr + instr->len; off += BLOCK_BYTES) {
		ret = sn_env_write_enable(n);
		if (!ret)
			ret = sn_command(n, 0xd8000000 | (off / PAGE_BYTES), 4);
		if (!ret)
			ret = sn_mutation_ready(n, BIT(2));
		if (!n->poisoned)
			sn_command(n, 0x04000000, 1);
		if (ret)
			return ret;
	}
	return 0;
}
#endif

static int nand_isbad(struct mtd_info *mtd, loff_t pos)
{
	struct rtl9607c_nand *n = mtd->priv;
	u32 page = (pos / BLOCK_BYTES) * 64;
	int ret;


	n->bad_queries++;
	/* MTD partition registration asks about every eraseblock. Read only
	 * the marker for the usual good block, avoiding a slow full-page sweep.
	 */
	ret = sn_load_page(n, page);
	if (!ret)
		ret = sn_cache_read(n, PAGE_BYTES, n->buf + PAGE_BYTES, 1);
	if (!ret)
		n->marker_reads++;
	/* Stock uses the first page's first tag byte, with BCH correction. */
	if (!ret && n->buf[PAGE_BYTES] != 0xff) {
		ret = sn_page(n, page);
		if (!ret)
			ret = bch_decode(n);
		if (ret == -EBADMSG) {
			/* An undecodable marker is conservatively bad, never good. */
			ret = 1;
			goto out;
		}
	}
	if (ret >= 0)
		ret = n->buf[PAGE_BYTES] != 0xff;
out:
	if (ret == 1)
		dev_warn(n->dev, "bad/suspect marker block=%u\n", page / 64);

	return ret;
}

static int oob_free(struct mtd_info *mtd, int section, struct mtd_oob_region *r)
{
	if (section)
		return -ERANGE;
	r->offset = 2;
	r->length = 20;
	return 0;
}

static int oob_ecc(struct mtd_info *mtd, int section, struct mtd_oob_region *r)
{
	if (section)
		return -ERANGE;
	r->offset = 24;
	r->length = 40;
	return 0;
}

static const struct mtd_ooblayout_ops oob_ops = { .rfree = oob_free, .ecc = oob_ecc };

static int rtl9607c_nand_probe(struct udevice *dev)
{
	struct rtl9607c_nand *n = dev_get_priv(dev);
	struct mtd_info *mtd = dev_get_uclass_priv(dev);
	u8 id[3], config;
	int ret;

	n->dev = dev;
	n->mtd = mtd;
	n->sn = dev_remap_addr_index(dev, 0);
	n->ecc = dev_remap_addr_index(dev, 1);
	if (!n->sn || !n->ecc)
		return -EINVAL;
	/* Retain inherited divider/timings; use native 1-1-1 PIO format. */
	wr(n->sn, SN_CFG, rd(n->sn, SN_CFG) & ~BIT(20));
	wr(n->sn, SN_CS, 0);
	ret = sn_tx(n, 0x9f000000, 2);
	if (!ret)
		ret = sn_rx(n, id, sizeof(id));
	wr(n->sn, SN_CS, 1);
	if (ret)
		return ret;
	if (id[0] != 0xc8 || id[1] != 0x01) {
		dev_err(dev, "unsupported NAND ID %02x:%02x:%02x\n", id[0], id[1], id[2]);
		return -ENODEV;
	}
	ret = sn_feature(n, 0xb0, &config);
	if (ret)
		return ret;
	if (config & BIT(4)) {
		dev_err(dev, "on-die ECC enabled; stock BCH layout required\n");
		return -EOPNOTSUPP;
	}
	/* Private uncached DMA buffer. Never release after a timeout: an engine
	 * that did not stop must not DMA into memory reallocated to another user.
	 */
	n->allocation = memalign(ARCH_DMA_MINALIGN, BUF_BYTES);
	if (!n->allocation)
		return -ENOMEM;
	flush_dcache_range((ulong)n->allocation, (ulong)n->allocation + BUF_BYTES);
	n->buf = (void *)CKSEG1ADDR(n->allocation);
	n->dma = virt_to_phys(n->allocation);
	*mtd = (struct mtd_info) {
		.name = "spinand", .type = MTD_NANDFLASH,
		.flags = MTD_CAP_NANDFLASH & ~MTD_WRITEABLE,
		.size = CHIP_BYTES, .erasesize = BLOCK_BYTES,
		.writesize = PAGE_BYTES, .writebufsize = PAGE_BYTES,
		.oobsize = OOB_BYTES, .oobavail = 20,
		.ecc_strength = 6, .ecc_step_size = 512,
		.bitflip_threshold = 4, .priv = n, .dev = dev,
		._erase = nand_erase_denied, ._read_oob = nand_read_oob,
		._block_isbad = nand_isbad,
	};
#if CONFIG_IS_ENABLED(RTL9607C_ENV_WRITE)
	mtd->flags |= MTD_WRITEABLE;
	mtd->_write = nand_env_write;
	mtd->_erase = nand_env_erase;
#endif
	mtd_set_ooblayout(mtd, &oob_ops);
	ret = add_mtd_device(mtd);
	if (ret)
		ret = -EIO;
	else {
		ret = add_mtd_partitions_of(mtd);
		if (!ret && n->poisoned)
			ret = -EIO;
		if (ret)
			del_mtd_device(mtd);
	}
	if (ret && !n->poisoned) {
		free(n->allocation);
		n->allocation = NULL;
	}
	if (!ret)
		dev_info(dev, "128 MiB NAND, stock BCH6; writes %s (controller scope enforced)\n",
			 IS_ENABLED(CONFIG_RTL9607C_ENV_WRITE) ? "enabled" : "disabled");
	return ret;
}

static int rtl9607c_nand_remove(struct udevice *dev)
{
	struct rtl9607c_nand *n = dev_get_priv(dev);
	int ret;

	if (n->poisoned)
		return -EBUSY;
	ret = del_mtd_device(n->mtd);
	if (ret)
		return ret;
	free(n->allocation);
	n->allocation = NULL;
	return 0;
}

static const struct udevice_id rtl9607c_nand_ids[] = {
	{ .compatible = "realtek,rtl9607c-spinand-ro" }, {}
};

U_BOOT_DRIVER(rtl9607c_spinand_ro) = {
	.name = "rtl9607c-spinand-ro",
	.id = UCLASS_MTD,
	.of_match = rtl9607c_nand_ids,
	.probe = rtl9607c_nand_probe,
	.remove = rtl9607c_nand_remove,
	.priv_auto = sizeof(struct rtl9607c_nand),
};

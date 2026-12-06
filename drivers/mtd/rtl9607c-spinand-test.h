// SPDX-License-Identifier: GPL-2.0-only
/* Read-only engineering command. No feature-register, clock or NAND writes.
 * Wider I/O is local to this invocation, restored even on failed comparison.
 * Uses the probed driver's private buffer and physical page offsets; it never
 * attaches UBI or reads into an arbitrary caller-supplied DMA address.
 */
static int do_nandreadtest(struct cmd_tbl *cmdtp, int flag, int argc,
                         char *const argv[])
{
	struct udevice *dev;
	struct rtl9607c_nand *n;
	u8 *reference = NULL, *result = NULL;
	unsigned long width, delay, pipeline, offset, count, rounds, mode;
	unsigned long start, elapsed, t, ready, cache, ecc, copy;
	unsigned long i, round, total;
	u32 crc, expected, old_delay;
	u8 old_width, feature;
	int ret = -EINVAL;

	if (argc != 9 || strict_strtoul(argv[1], 10, &width) ||
					strict_strtoul(argv[2], 10, &delay) ||
					strict_strtoul(argv[3], 10, &pipeline) ||
					strict_strtoul(argv[4], 16, &offset) ||
					strict_strtoul(argv[5], 10, &count) ||
					strict_strtoul(argv[6], 10, &rounds) ||
					strict_strtoul(argv[7], 10, &mode) || strcmp(argv[8], "verify") ||
					width > 2 || (delay != 0 && delay != 1 && delay != 50) ||
					pipeline > 1 || mode > 4 || !count || count > 8192 ||
					!rounds || rounds > 8 || offset % PAGE_BYTES ||
					offset >= CHIP_BYTES || count > (CHIP_BYTES - offset) / PAGE_BYTES)
		return CMD_RET_USAGE;
	ret = uclass_get_device_by_driver(UCLASS_MTD,
           DM_DRIVER_GET(rtl9607c_spinand_ro), &dev);
	if (ret)
		return CMD_RET_FAILURE;
	n = dev_get_priv(dev);
	if (n->poisoned)
		return CMD_RET_FAILURE;
	old_width = n->read_width;
	old_delay = n->read_poll_us;
	total = count * (PAGE_BYTES + OOB_BYTES);
	reference = malloc(total);
	result = malloc(total);
	if (!reference || !result) {
		ret = -ENOMEM;
		goto out;
	}
	ret = sn_feature(n, 0xb0, &feature);
	if (ret)
		goto out;
	printf("NANDTEST width=%lu delay=%lu pipeline=%lu mode=%lu offset=%08lx pages=%lu cfg=%08x feature=%02x\n",
        width, delay, pipeline, mode, offset, count, rd(n->sn, SN_CFG), feature);
	/* Baseline is always known single-lane DMA, original 50-us polling. */
	n->read_width = 0;
	n->read_poll_us = 50;
	for (i = 0; i < count; i++) {
		ret = sn_page(n, offset / PAGE_BYTES + (mode == 2 || mode == 3 ? 0 : i));
		if (ret)
			goto out;
		if (mode == 1 || mode == 4) {
			ret = bch_decode(n);
			if (ret < 0)
				goto out;
		}
		if (mode == 4) {
			memcpy(reference + i * PAGE_BYTES, n->buf, PAGE_BYTES);
			memcpy(reference + count * PAGE_BYTES + i * OOB_BYTES,
			       n->buf + PAGE_BYTES, OOB_BYTES);
		} else {
			memcpy(reference + i * (PAGE_BYTES + OOB_BYTES), n->buf,
			       PAGE_BYTES + OOB_BYTES);
		}
	}
	expected = crc32(0, reference, total);
	n->read_width = width;
	n->read_poll_us = delay;
	for (round = 0; round < rounds; round++) {
		ready = cache = ecc = copy = 0;
		printf("NANDTEST BEGIN %lu\n", round);
		flush();
		start = timer_get_us();
		if (mode == 4) {
			struct mtd_oob_ops ops = {
				.mode = MTD_OPS_PLACE_OOB,
				.datbuf = result, .len = count * PAGE_BYTES,
				.oobbuf = result + count * PAGE_BYTES,
				.ooblen = count * OOB_BYTES,
			};
			ret = nand_read_oob(n->mtd, offset, &ops);
			if (ret < 0 || ops.retlen != ops.len ||
			    ops.oobretlen != ops.ooblen)
				goto out;
			goto benchmark_complete;
		}
		if (pipeline && mode < 2) {
			ret = sn_start_page(n, offset / PAGE_BYTES);
			if (ret)
				goto out;
		}
		for (i = 0; i < count; i++) {
			if (mode == 3) {
				ret = sn_cache_read(n, 0, n->buf, PAGE_BYTES + OOB_BYTES);
				if (ret)
					goto out;
				continue;
			}
			t = timer_get_us();
			if (mode < 2) {
				ret = pipeline ? sn_finish_page(n, offset / PAGE_BYTES + i) :
          sn_load_page(n, offset / PAGE_BYTES + i);
				if (ret)
					goto out;
			}
			ready += timer_get_us() - t;
			t = timer_get_us();
			ret = sn_cache_read(n, 0, n->buf, PAGE_BYTES + OOB_BYTES);
			if (ret)
				goto out;
			cache += timer_get_us() - t;
			if (pipeline && mode < 2 && i + 1 < count) {
				ret = sn_start_page(n, offset / PAGE_BYTES + i + 1);
				if (ret)
					goto out;
			}
			t = timer_get_us();
			if (mode == 1 || mode == 4) {
				ret = bch_decode(n);
				if (ret < 0)
					goto out;
			}
			ecc += timer_get_us() - t;
			t = timer_get_us();
			/* The cached alias is read-only and was flushed on allocation. Both
    * NAND DMA and BCH have completed before invalidation. Never write
    * this alias: the controller retains uncached ownership of the buffer.
    */
			memcpy(result + i * (PAGE_BYTES + OOB_BYTES), sn_cpu_view(n),
          PAGE_BYTES + OOB_BYTES);
			copy += timer_get_us() - t;
		}
benchmark_complete:
		elapsed = timer_get_us() - start;
		if (mode == 3) {
			/* Cache-engine ceiling only: one array page, no per-page CPU copy.
    * Verify the final received page, not a unique-page NAND workload.
    */
			for (i = 0; i < count; i++)
				memcpy(result + i * (PAGE_BYTES + OOB_BYTES), sn_cpu_view(n),
           PAGE_BYTES + OOB_BYTES);
			puts("NANDTEST CACHE-ENGINE-ONLY final-page verification\n");
		}
		printf("NANDTEST END round=%lu us=%lu ready=%lu cache=%lu bch=%lu copy=%lu\n",
         round, elapsed, ready, cache, ecc, copy);
		crc = crc32(0, result, total);
		if (crc != expected || memcmp(reference, result, total)) {
			printf("NANDTEST MISMATCH expected=%08x actual=%08x raw=%08x\n", expected, crc, crc32(0, n->buf, PAGE_BYTES + OOB_BYTES));
			for (i = 0; i < total; i++)
				if (reference[i] != result[i]) {
					printf("NANDTEST FIRST-DIFF offset=%lu expected=%02x result=%02x\n", i, reference[i], result[i]);
					break;
				}
			ret = -EBADMSG;
			goto out;
		}
		printf("NANDTEST VERIFIED bytes=%lu crc=%08x corrected=%llu failed=%llu timeouts=%llu sectors=%llu\n",
         count * PAGE_BYTES, crc, n->corrected, n->failed, n->timeouts, n->bch_sectors);
	}
	ret = 0;
out:
	n->read_width = old_width;
	n->read_poll_us = old_delay;
	/* A prefetched read may still be finishing after failure. Never issue a
  * reset/write; wait for its completion before returning to other commands.
  */
	if (!n->poisoned) {
		int endret = sn_finish_page(n, n->last_page);
		if (!ret)
			ret = endret;
	}
	free(reference);
	free(result);
	printf("NANDTEST RESULT=%d restored_width=%u poisoned=%u\n", ret,
        n->read_width, n->poisoned);
	return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(nandreadtest, 9, 0, do_nandreadtest,
	"read-only NAND throughput and exact-data verification",
	"<width:0/1/2> <poll-us:0/1/50> <pipeline:0/1> <offset-hex> <pages:1..8192> <rounds:1..8> <mode:0-raw/1-BCH/2-cache-copy/3-cache-engine-only/4-MTD-BCH-stream> verify");

/* Fault injection affects only the private DRAM buffer, never NAND. */
static int do_nandfaulttest(struct cmd_tbl *cmdtp, int flag, int argc,
                          char *const argv[])
{
	struct udevice *dev;
	struct rtl9607c_nand *n;
	u8 *reference;
	unsigned long page, limit, sector, bits;
	int ret;
	if (argc != 2 || strict_strtoul(argv[1], 16, &page) ||
					page >= CHIP_BYTES / PAGE_BYTES - 64)
		return CMD_RET_USAGE;
	ret = uclass_get_device_by_driver(UCLASS_MTD,
          DM_DRIVER_GET(rtl9607c_spinand_ro), &dev);
	if (ret)
		return CMD_RET_FAILURE;
	n = dev_get_priv(dev);
	reference = malloc(PAGE_BYTES + OOB_BYTES);
	if (!reference)
		return CMD_RET_FAILURE;
	limit = page + 64;
	/* Select a page whose four sectors actually have programmed parity. */
	for (; page < limit; page++) {
		ret = sn_page(n, page);
		if (ret)
			goto out;
		for (sector = 0; sector < 4; sector++) {
			u8 tag[16];
			memcpy(tag, n->buf + PAGE_BYTES + sector * 6, 6);
			memcpy(tag + 6, n->buf + PAGE_BYTES + 24 + sector * 10, 10);
			if (erased_sector(sn_cpu_view(n) + sector * 512, tag) >= 0)
				break;
		}
		if (sector == 4)
			break;
	}
	if (page == limit) {
		ret = -ENODATA;
		goto out;
	}
	ret = bch_decode(n);
	if (ret < 0)
		goto out;
	memcpy(reference, sn_cpu_view(n), PAGE_BYTES + OOB_BYTES);
	for (sector = 0; sector < 4; sector++) {
		for (bits = 1; bits <= 6; bits++) {
			ret = sn_page(n, page);
			if (ret)
				goto out;
			n->buf[sector * 512 + 16] ^= (1U << bits) - 1;
			n->cached_valid = false;
			if (n->next_allocation) {
				sn_swap_buffers(n);
				ret = sn_cache_begin(n);
				sn_swap_buffers(n);
				if (ret)
					goto out;
			}
			ret = bch_decode(n);
			if (n->dma_active) {
				int endret = sn_cache_finish(n);
				if (endret && ret >= 0)
					ret = endret;
			}
			if (ret != bits || memcmp(reference, sn_cpu_view(n),
                              PAGE_BYTES + OOB_BYTES)) {
				printf("NANDFAULT FAIL sector=%lu bits=%lu ret=%d\n", sector, bits, ret);
				ret = -EBADMSG;
				goto out;
			}
			if (n->next_allocation) {
				sn_swap_buffers(n);
				ret = bch_decode(n);
				if (ret >= 0 && memcmp(reference, sn_cpu_view(n),
				                      PAGE_BYTES + OOB_BYTES))
					ret = -EBADMSG;
				sn_swap_buffers(n);
				if (ret < 0)
					goto out;
			}
		}
	}
	puts("NANDFAULT PASS: 1..6 DRAM bit errors corrected in all four sectors with concurrent NAND DMA\n");
	ret = 0;
out:
	free(reference);
	return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}
U_BOOT_CMD(nandfaulttest, 2, 0, do_nandfaulttest,
	"test BCH correction and cached CPU visibility using RAM bit flips only",
	"<start-page-hex>");

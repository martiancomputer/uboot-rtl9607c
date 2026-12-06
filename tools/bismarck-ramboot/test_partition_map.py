#!/usr/bin/env python3
"""Exercise the production parser and board admission without touching NAND."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
parser = (root / 'drivers/mtd/mtdpart.c').read_text()
board = (root / 'board/realtek/phoebus/factory-env.c').read_text()
prefix = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
#define SZ_4K 4096
#define MTD_WRITEABLE 0x400
#define div_u64(a, b) ((a) / (b))
#define do_div(a, b) ((a) % (b))
struct mtd_info { u64 size; int writesize; void *ecclayout; };
struct mtd_partition { u64 size, offset; const char *name; int mask_flags; void *ecclayout; };
static int hex_to_bin(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
void mtd_free_parsed_partitions(struct mtd_partition *, unsigned int);
'''
defines = parser[parser.index('#define MTD_SIZE_REMAINING'):parser.index('bool mtd_partitions_used')]
functions = parser[parser.index('static int parse_partition_number'):parser.index('void mtd_free_parsed_partitions(')]
free_func = parser[parser.index('void mtd_free_parsed_partitions('):].split('\n}', 1)[0] + '\n}'
validate = board[board.index('static bool valid_partition_map'):board.index('int rtl9607c_factory_env_policy')]
suffix = r'''
int main(void) {
    assert(valid_partition_map("mtdparts=spinand:1M(boot)ro,1M(env),126M(system)"));
    assert(valid_partition_map("mtdparts=spinand:0x100000(boot)ro,0x100000(env),0x7e00000(system)"));
    assert(valid_partition_map("mtdparts=spinand:1048576(boot),1MiB(env),-(system)"));
    assert(valid_partition_map("mtdparts=spinand:1m(boot),1M(env),2M@4M(gap),-(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M@0(env),-(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),2M@1M(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),1M(env)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env)ro,-(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),1M@0x8000000(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),1M@0x200001(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),0x1000000000000000000100000(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),18446744073709551615M(system)"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),-(system),"));
    assert(!valid_partition_map("mtdparts=spinand:1M(boot),1M(env),1M@(system)"));
    assert(!valid_partition_map("mtdparts=spi-nand:1M(boot),1M(env),-(system)"));
    struct mtd_info geometry = {.size=0x8000000, .writesize=2048};
    struct mtd_partition *parts;
    int count;
    const char *text = "1M@4M(example),1M(following),-(rest)";
    assert(!mtd_parse_partitions(&geometry, &text, &parts, &count) && count == 3);
    assert(parts[1].offset == 0x500000 && parts[2].offset == 0x600000);
    assert(parts[2].size == geometry.size - 0x600000);
    mtd_free_parsed_partitions(parts, count);
    const char *invalid[] = {
        "1M(example),", "1M(example),;", "0x(example)",
        "0x10000000000000000(example)", "18446744073709551615(example)",
        "1M@0x8000000(example)", "128M@1M(example)"
    };
    for (unsigned int i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        text = invalid[i];
        assert(mtd_parse_partitions(&geometry, &text, &parts, &count) < 0);
    }
    text = "0X100000(example),01000000(octal),1MiB(suffix)";
    assert(!mtd_parse_partitions(&geometry, &text, &parts, &count));
    assert(count == 3 && parts[0].size == 0x100000 &&
           parts[1].size == 01000000 && parts[2].size == 0x100000);
    mtd_free_parsed_partitions(parts, count);
    puts("PASS: equivalent sizes, protected geometry, explicit offsets, remaining size and malformed maps");
}
'''
with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    (work / 'test.c').write_text(prefix + defines + functions + free_func + validate + suffix)
    subprocess.run(['cc', '-std=c11', '-O1', '-g', '-fsanitize=address,undefined',
                    '-o', str(work / 'test'), str(work / 'test.c')], check=True)
    subprocess.run([str(work / 'test')], check=True)

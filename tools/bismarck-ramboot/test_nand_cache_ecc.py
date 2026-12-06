#!/usr/bin/env python3
"""Run the actual BCH decoder with separate mock cached/DMA memory aliases."""
from pathlib import Path
import subprocess
import tempfile
src=(Path(__file__).resolve().parents[2]/'drivers/mtd/rtl9607c-spinand-ro.c').read_text()
a=src.index('static const u8 *sn_cpu_view(')
b=src.index('static int nand_read_oob(',a)
prefix=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;typedef uint32_t u32;typedef unsigned long ulong;
#define BUF_BYTES 4096
#define PAGE_BYTES 2048
#define SCRATCH_OFF 2176
#define ECC_CFG 0
#define ECC_TRIG 8
#define ECC_DATA 12
#define ECC_TAG 16
#define ECC_STATUS 20
#define ECC_IRQ 24
#define BIT(n) (1U<<(n))
#define GENMASK(h,l) (((~0U)<<(l))&((~0U)>>(31-(h))))
#define __aligned(n) __attribute__((aligned(n)))
#define hweight32(x) __builtin_popcount((u32)(x))
#define max(a,b) ((a)>(b)?(a):(b))
#define max_t(t,a,b) max((t)(a),(t)(b))
#define wmb() ((void)0)
#define rmb() ((void)0)
#define dev_warn(...) ((void)0)
#define dev_err(...) ((void)0)
struct mtd_info {struct {unsigned corrected,failed;}ecc_stats;};
struct rtl9607c_nand {u8 *buf,*allocation;void *ecc,*dev;u32 dma,last_page,last_ecc,last_ecc_page;unsigned corrected,failed,timeouts,bch_sectors;bool poisoned,cached_valid;struct mtd_info *mtd;};
static u8 ram[4096] __aligned(32),cache[4096] __aligned(32),expected[4096] __aligned(32);
static unsigned data_address,statuses[4],invalidations,triggers;
static bool timeout;
static u32 load_unaligned(const u32 *p){u32 v;memcpy(&v,p,4);return v;}
#define get_unaligned(p) load_unaligned(p)
static void invalidate_dcache_range(ulong from,ulong to){assert(from==(ulong)cache&&to==(ulong)cache+4096);memcpy(cache,ram,4096);invalidations++;}
static u32 rd(void *base,unsigned reg){(void)base;(void)reg;return 0x00101003;}
static void wr(void *base,unsigned reg,u32 val){(void)base;if(reg==ECC_DATA)data_address=val;if(reg==ECC_TRIG){unsigned sector=(data_address-0x1000)/512;assert(sector<4);memcpy(ram+sector*512,expected+sector*512,512);memcpy(ram+SCRATCH_OFF,expected+2048+sector*6,6);memcpy(ram+SCRATCH_OFF+6,expected+2048+24+sector*10,10);triggers++;}}
static int poll(u32 *value){*value=statuses[(data_address-0x1000)/512];return timeout?-ETIMEDOUT:0;}
#define read_poll_timeout(op,v,condition,delay,bound,base,reg) poll(&(v))
'''
suffix=r'''
static void init(struct rtl9607c_nand *n,struct mtd_info *m){memset(n,0,sizeof(*n));memset(m,0,sizeof(*m));n->buf=ram;n->allocation=cache;n->dma=0x1000;n->mtd=m;timeout=false;invalidations=triggers=0;memset(statuses,0,sizeof statuses);for(unsigned i=0;i<4096;i++)ram[i]=expected[i]=(i*37+19)&255;memset(cache,0x55,4096);}
int main(void){struct rtl9607c_nand n;struct mtd_info m;
 init(&n,&m);assert(bch_decode(&n)==0);assert(triggers==4&&n.cached_valid);assert(memcmp(sn_cpu_view(&n),expected,2112)==0);assert(invalidations==1);
 for(unsigned sector=0;sector<4;sector++)for(unsigned bits=1;bits<=6;bits++){
  init(&n,&m);ram[sector*512+17]^=(1U<<bits)-1;ram[2048+sector*6]^=1;statuses[sector]=bits<<12;
  assert(bch_decode(&n)==(int)bits);assert(!n.cached_valid);assert(memcmp(sn_cpu_view(&n),expected,2112)==0);assert(m.ecc_stats.corrected==bits&&invalidations==2);
 }
 init(&n,&m);memset(ram,255,4096);ram[13]^=1;assert(bch_decode(&n)==1);assert(!n.cached_valid&&triggers==0);const u8 *p=sn_cpu_view(&n);for(unsigned i=0;i<2112;i++)assert(p[i]==255);
 init(&n,&m);statuses[0]=BIT(8);assert(bch_decode(&n)==-EBADMSG);assert(m.ecc_stats.failed==1&&!n.cached_valid);
 init(&n,&m);statuses[0]=7<<12;assert(bch_decode(&n)==-EBADMSG&&!n.cached_valid);
 init(&n,&m);timeout=true;assert(bch_decode(&n)==-ETIMEDOUT&&n.poisoned&&n.timeouts==1);
 puts("PASS: actual BCH/cache aliases, no-error cache reuse, 24 correction cases, erased correction, ECC failures and timeout quarantine");}
'''
with tempfile.TemporaryDirectory() as directory:
 p=Path(directory);(p/'test.c').write_text(prefix+src[a:b]+suffix)
 subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-o',str(p/'test'),str(p/'test.c')],check=True)
 subprocess.run([str(p/'test')],check=True)

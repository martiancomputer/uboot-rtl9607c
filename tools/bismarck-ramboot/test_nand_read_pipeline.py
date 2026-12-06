#!/usr/bin/env python3
"""Exercise the production multi-page NAND read loop with strict engine mocks."""
from pathlib import Path
import subprocess
import tempfile
source = (Path(__file__).resolve().parents[2] / 'drivers/mtd/rtl9607c-spinand-ro.c').read_text()
a = source.index('static int nand_read_oob(')
b = source.index('static int nand_erase_denied(', a)
prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef long long loff_t;
#define PAGE_BYTES 2048
#define OOB_BYTES 64
#define CHIP_BYTES (128*1024*1024)
#define MTD_OPS_RAW 0
#define MTD_OPS_PLACE_OOB 1
#define MTD_OPS_AUTO_OOB 2
#define min_t(type,a,b) ((type)(a)<(type)(b)?(type)(a):(type)(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define schedule() ((void)0)
struct rtl9607c_nand {u8 *buf,*next_buf;void *next_allocation;bool poisoned,dma_active;unsigned pages,raw_pages;u32 last_page;};
struct mtd_info {void *priv;};
struct mtd_oob_ops {int mode;size_t len,ooblen,ooboffs,retlen,oobretlen;u8 *datbuf,*oobbuf;};
static int pending=-1,loaded=-1,decode_error;
static unsigned starts,finishes;static u8 *dma_target;
static int sn_start_page(struct rtl9607c_nand *n,u32 page){(void)n;assert(pending==-1);assert(page<CHIP_BYTES/PAGE_BYTES);pending=page;starts++;return 0;}
static int sn_finish_page(struct rtl9607c_nand *n,u32 page){assert(pending==(int)page);pending=-1;loaded=page;n->last_page=page;finishes++;return 0;}
static int sn_load_page(struct rtl9607c_nand *n,u32 page){sn_start_page(n,page);return sn_finish_page(n,page);}
static int sn_cache_read(struct rtl9607c_nand *n,unsigned column,u8 *buf,unsigned len){assert(loaded==(int)n->last_page);assert(!column && len==2112 && buf==n->buf);memset(buf,n->last_page&255,len);loaded=-1;return 0;}
static int sn_cache_begin(struct rtl9607c_nand *n){assert(!n->dma_active && loaded==(int)n->last_page);memset(n->buf,n->last_page&255,2112);loaded=-1;n->dma_active=true;dma_target=n->buf;return 0;}
static int sn_cache_finish(struct rtl9607c_nand *n){assert(n->dma_active);n->dma_active=false;return 0;}
static void sn_swap_buffers(struct rtl9607c_nand *n){u8 *t=n->buf;n->buf=n->next_buf;n->next_buf=t;}
static int bch_decode(struct rtl9607c_nand *n){if(n->dma_active)assert(n->buf!=dma_target);assert(n->buf[0]==(n->last_page&255));if(decode_error==-ETIMEDOUT)n->poisoned=true;return decode_error;}
static const u8 *sn_cpu_view(struct rtl9607c_nand *n){return n->buf;}
'''
suffix = r'''
static void reset(void){pending=loaded=-1;decode_error=0;starts=finishes=0;}
int main(void){
 u8 page[2112],data[6144],oob[192];
 struct rtl9607c_nand n={.buf=page};struct mtd_info m={.priv=&n};
 struct mtd_oob_ops op={.mode=MTD_OPS_AUTO_OOB,.len=6144,.datbuf=data};
 reset();assert(nand_read_oob(&m,0,&op)==0);assert(starts==3&&finishes==3&&pending==-1);assert(op.retlen==6144);
 for(unsigned i=0;i<6144;i++)assert(data[i]==i/2048);
 reset();op=(struct mtd_oob_ops){.mode=MTD_OPS_PLACE_OOB,.len=4097,.ooblen=130,.ooboffs=2,.datbuf=data,.oobbuf=oob};
 assert(nand_read_oob(&m,7,&op)==0);assert(op.retlen==4097&&op.oobretlen==130&&pending==-1);assert(starts==3&&finishes==3);
 reset();op=(struct mtd_oob_ops){.mode=MTD_OPS_RAW,.len=4096,.datbuf=data};assert(nand_read_oob(&m,CHIP_BYTES-2048,&op)==-EINVAL);assert(op.retlen==2048&&starts==1&&pending==-1);
 reset();decode_error=-EBADMSG;op=(struct mtd_oob_ops){.mode=MTD_OPS_AUTO_OOB,.len=6144,.datbuf=data};assert(nand_read_oob(&m,0,&op)==-EBADMSG);assert(op.retlen==6144&&pending==-1);
 reset();decode_error=-EINVAL;op.retlen=0;assert(nand_read_oob(&m,0,&op)==-EINVAL);assert(pending==-1&&starts==2&&finishes==2);
 reset();decode_error=-ETIMEDOUT;assert(nand_read_oob(&m,0,&op)==-ETIMEDOUT);assert(n.poisoned&&pending==1); /* quarantined engine, no retry */
 reset();n.poisoned=false;u8 second[2112];n.next_allocation=second;n.next_buf=second;op=(struct mtd_oob_ops){.mode=MTD_OPS_AUTO_OOB,.len=6144,.datbuf=data};
 assert(!nand_read_oob(&m,0,&op));assert(starts==3&&finishes==3&&pending==-1&&!n.dma_active);for(unsigned i=0;i<6144;i++)assert(data[i]==i/2048);
 reset();decode_error=-ETIMEDOUT;assert(nand_read_oob(&m,0,&op)==-ETIMEDOUT);assert(n.poisoned&&pending==-1&&!n.dma_active);
 puts("PASS: actual read loop, partial main/OOB, chip-end bound, ECC error, prefetch drain and poisoned timeout");
}
'''
with tempfile.TemporaryDirectory() as directory:
    work=Path(directory)
    (work/'test.c').write_text(prefix+source[a:b]+suffix)
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-o',str(work/'test'),str(work/'test.c')],check=True)
    subprocess.run([str(work/'test')],check=True)

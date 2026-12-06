#!/usr/bin/env python3
"""Run the production full-page DMA path with mocked registers, without NAND."""
from pathlib import Path
import subprocess
import tempfile
root = Path(__file__).resolve().parents[2]
text = (root / 'drivers/mtd/rtl9607c-spinand-ro.c').read_text()
functions = text[text.index('static int sn_dma_begin'):text.index('static int sn_page(')]
prefix = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint32_t u32;
#define PAGE_BYTES 2048
#define OOB_BYTES 64
#define BUF_BYTES 4096
#define ARCH_DMA_MINALIGN 32
#define SN_CS 4
#define SN_DMA_TRIG 0x18
#define SN_DMA_ADDR 0x1c
#define SN_DMA_LEN 0x24
#define SN_STATUS 0x40
#define SN_DMA_BUSY 0x26
struct rtl9607c_nand {void *allocation,*sn,*dev;u8 *buf;u32 dma;bool poisoned,cached_valid;unsigned int timeouts;unsigned char read_width;bool dma_active,next_cached_valid;void *next_allocation;u8 *next_buf;u32 next_dma;};
struct event {unsigned int reg,value;} events[32];
static unsigned int count,rx_count,tx_count,wait_count,fail_wait;
static bool timeout;
static void event(unsigned int reg,unsigned int val){assert(count<32);events[count++]=(struct event){reg,val};}
#define swap(a,b) do {__typeof__(a) temp=(a);(a)=(b);(b)=temp;} while(0)
#define wmb() event(0x100,0)
#define rmb() event(0x104,0)
#define dev_err(...) ((void)0)
static void wr(void *base,unsigned int reg,u32 val){(void)base;event(reg,val);}
static int sn_select(struct rtl9607c_nand *n,bool inactive){wr(n->sn,SN_CS,inactive);return 0;}
static int sn_wait(struct rtl9607c_nand *n){wait_count++;if(wait_count==fail_wait){n->poisoned=true;n->timeouts++;return -ETIMEDOUT;}return 0;}
static int sn_tx(struct rtl9607c_nand *n,u32 word,unsigned int len){(void)n;tx_count++;assert(word==0x03000000 || word==0x03080000 || word==0x3b000000 || word==0x6b000000);assert(len==4);return 0;}
static int sn_rx(struct rtl9607c_nand *n,u8 *buf,unsigned int len){(void)n;rx_count++;memset(buf,0xa5,len);return 0;}
static int poll(u32 *status){event(0x108,0);*status=timeout?SN_DMA_BUSY:0;return timeout?-ETIMEDOUT:0;}
#define read_poll_timeout(op,v,cond,delay,bound,base,reg) poll(&(v))
static void reset(void){count=rx_count=tx_count=wait_count=fail_wait=0;timeout=false;}
'''
suffix = r'''
int main(void){
 u8 buffer[4096],partial[4];
 struct rtl9607c_nand n={.allocation=buffer,.buf=buffer,.dma=0x03000000};
 reset();assert(!sn_cache_read(&n,0,buffer,2112));
 assert(tx_count==1 && rx_count==0 && count==8);
 assert(events[0].reg==SN_CS && events[0].value==0);
 assert(events[1].reg==0x100);
 assert(events[2].reg==SN_DMA_ADDR && events[2].value==n.dma);
 assert(events[3].reg==SN_DMA_LEN && events[3].value==2112);
 assert(events[4].reg==SN_DMA_TRIG && events[4].value==0);
 assert(events[5].reg==0x108 && events[6].reg==0x104);
 assert(events[7].reg==SN_CS && events[7].value==1);
 for(unsigned int width=1;width<=2;width++){
  reset();n.read_width=width;assert(!sn_cache_read(&n,0,buffer,2112));
  assert(events[3].reg==SN_DMA_LEN && events[3].value==((width<<28)|2112));
 }
 n.read_width=0;
 reset();assert(!sn_cache_read(&n,2048,partial,1));assert(rx_count==1 && count==2);
 reset();assert(sn_cache_read(&n,2112,partial,1)==-EINVAL && count==0);
 assert(sn_cache_read(&n,2111,partial,2)==-EINVAL && count==0);
 reset();n.dma++;assert(sn_cache_read(&n,0,buffer,2112)==-EINVAL);n.dma--;
 reset();n.dma=0x10000000;assert(sn_dma_begin(&n)==-EINVAL && count==0);n.dma=0x03000000;
 reset();timeout=true;assert(sn_cache_read(&n,0,buffer,2112)==-ETIMEDOUT);
 assert(n.poisoned && n.dma_active && n.timeouts==1 && events[count-1].reg==0x108);
 reset();assert(sn_cache_read(&n,0,buffer,2112)==-EIO && count==0 && tx_count==0);
 n.poisoned=false;n.dma_active=false;n.timeouts=0;reset();fail_wait=2;
 assert(sn_cache_read(&n,0,buffer,2112)==-ETIMEDOUT && n.poisoned);
 for(unsigned int i=0;i<count;i++)assert(events[i].reg!=SN_DMA_TRIG);
 sn_swap_buffers(&n);sn_swap_buffers(&n);assert(n.buf==buffer);
 puts("PASS: DMA registers/order/bounds, partial PIO, timeout poison, no retry reuse");
}
'''
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    (work/'test.c').write_text(prefix+functions+suffix)
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                    '-o',str(work/'test'),str(work/'test.c')],check=True)
    subprocess.run([str(work/'test')],check=True)

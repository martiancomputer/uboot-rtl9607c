#!/usr/bin/env python3
"""Regression-test actual chip-select acknowledgements and timeout bounds."""
from pathlib import Path
import subprocess
import tempfile
s=(Path(__file__).resolve().parents[2]/'drivers/mtd/rtl9607c-spinand-ro.c').read_text()
a=s.index('static int sn_select(');b=s.index('static int sn_feature(',a)
prefix=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
typedef uint32_t u32;
#define SN_CS 4
#define SN_STATUS 64
#define BIT(n) (1U<<(n))
struct rtl9607c_nand {void *sn;unsigned timeouts;bool poisoned,dma_active;};
static unsigned writes,polls,state,target;static bool slow,timeout,waitfail;
static int sn_wait(struct rtl9607c_nand *n){(void)n;return waitfail?-ETIMEDOUT:0;}
static void wr(void *base,unsigned reg,u32 v){(void)base;assert(reg==SN_CS);writes++;target=v;if(!slow)state=v;}
static u32 rd(void *base,unsigned reg){(void)base;assert(reg==SN_STATUS);return state;}
static int poll(u32 *v){polls++;if(timeout)return -ETIMEDOUT;state=target;*v=state;return 0;}
#define read_poll_timeout(op,v,condition,delay,bound,base,reg) poll(&(v))
'''
suffix=r'''
int main(void){struct rtl9607c_nand n={0};
 assert(!sn_select(&n,true)&&state==1&&writes==1&&polls==0);
 slow=true;assert(!sn_select(&n,false)&&state==0&&polls==1);
 assert(!sn_select(&n,true)&&state==1&&polls==2); /* high was observed before next low */
 timeout=true;assert(sn_select(&n,false)==-ETIMEDOUT&&n.poisoned&&n.timeouts==1);
 n.dma_active=true;unsigned active_before=writes;assert(sn_select(&n,true)==-EBUSY&&writes==active_before);n.dma_active=false;
 waitfail=true;unsigned before=writes;assert(sn_select(&n,true)==-ETIMEDOUT&&writes==before);
 puts("PASS: actual select/deassert acknowledgement, asynchronous state, bounded timeout and no command after failed idle wait");}
'''
with tempfile.TemporaryDirectory() as directory:
 p=Path(directory);(p/'test.c').write_text(prefix+s[a:b]+suffix)
 subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-o',str(p/'test'),str(p/'test.c')],check=True)
 subprocess.run([str(p/'test')],check=True)

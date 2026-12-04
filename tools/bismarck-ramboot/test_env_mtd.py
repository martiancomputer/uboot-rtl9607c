#!/usr/bin/env python3
"""Exercise upstream-backend production code against an in-memory MTD model.

No device is opened. Save/erase tests modify only a host heap array.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root/'env/mtd.c').read_text()
body = source[source.index('static int setup_mtd_device'):source.index('__weak void *env_mtd_get_env_addr')]
prefix = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <zlib.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
typedef long long loff_t;
static int enforce_board_mapping;
#define IS_ENABLED(option) enforce_board_mapping
#define CONFIG_ENV_SIZE 1048576u
#define CONFIG_ENV_OFFSET 0u
#define CONFIG_ENV_MTD_DEV "env"
#define ARCH_DMA_MINALIGN 64
#define MTD_WRITEABLE 1
#define H_EXTERNAL 1
#define ENV_VALID 1
#define ENV_INVALID 0
#define min_t(t,a,b) ((t)(a)<(t)(b)?(t)(a):(t)(b))
#define DIV_ROUND_UP_ULL(a,b) (((a)+(b)-1)/(b))
#define IS_ERR_OR_NULL(p) (!(p) || (intptr_t)(p)<0)
#define PTR_ERR(p) ((int)(intptr_t)(p))
struct mtd_info {u64 size;u32 writesize,erasesize,flags; const char *name; struct mtd_info *parent;u64 offset;};
struct erase_info {struct mtd_info *mtd;u64 addr,len;};
typedef struct {u32 crc;u8 data[CONFIG_ENV_SIZE-4];} env_t;
static struct {int env_valid;} gd_data;
#define gd (&gd_data)
static struct mtd_info chip={.name="spinand"};
static struct mtd_info flash={
 .size=CONFIG_ENV_SIZE,.writesize=2048,.erasesize=131072,.flags=MTD_WRITEABLE,
 .name="env",.parent=&chip,.offset=0x100000,
};
static u8 storage[CONFIG_ENV_SIZE];
static int missing, probe_error, mode, bad, bad_error, defaults, imports, refs, reads, writes, erases;
static void env_set_default(const char *why,int flags){(void)why;(void)flags;defaults++;}
static int mtd_probe_devices(void){return probe_error;}
static struct mtd_info *get_mtd_device_nm(const char *name){assert(!strcmp(name,"env"));if(missing)return (void *)(intptr_t)-ENODEV;refs++;return &flash;}
static void put_mtd_device(struct mtd_info *p){assert(p==&flash);refs--;assert(refs==0);}
static int mtd_is_bitflip(int err){return err==-EUCLEAN;}
static int mtd_block_isbad(struct mtd_info *m,u64 pos){assert(pos+m->erasesize<=m->size);if(bad_error)return -EIO;return bad && pos==0;}
static int mtd_read(struct mtd_info *m,u64 pos,size_t n,size_t *got,void *buf){
 assert(pos<=m->size && n<=m->size-pos);reads++;*got=0;
 if(mode==1)return 0;if(mode==4)return -EBADMSG;
 if(mode==2 && n>7)n=7;
 memcpy(buf,storage+pos,n);*got=n;return mode==3?-EUCLEAN:0;
}
static int mtd_write(struct mtd_info *m,u64 pos,size_t n,size_t *done,const void *buf){
 assert(pos+n<=m->size);writes++;*done=mode==5?n/2:n;memcpy(storage+pos,buf,*done);return 0;
}
static int mtd_erase(struct mtd_info *m,struct erase_info *e){assert(e->addr+e->len<=m->size);erases++;memset(storage+e->addr,255,e->len);return 0;}
static u32 be32(const u8 *p){return (u32)p[0]<<24|(u32)p[1]<<16|(u32)p[2]<<8|p[3];}
static int env_import(const char *p,int check,int flags){(void)check;(void)flags;imports++;if(be32((const u8*)p)!=crc32(0,(const void*)(p+4),CONFIG_ENV_SIZE-4)){env_set_default("CRC",0);return -ENOMSG;}return 0;}
static int env_export(env_t *out){memset(out,0,sizeof(*out));memcpy(out->data,"synthetic=changed",18);u32 c=crc32(0,out->data,sizeof(out->data));u8 *p=(void*)out;p[0]=c>>24;p[1]=c>>16;p[2]=c>>8;p[3]=c;return 0;}
'''
test = r'''
static void reset(void){missing=probe_error=mode=bad=bad_error=defaults=imports=refs=reads=writes=erases=0;flash.size=CONFIG_ENV_SIZE;flash.flags=MTD_WRITEABLE;env_export((env_t*)storage);}
int main(void){
 reset();assert(env_mtd_load()==0 && imports==1 && refs==0 && gd->env_valid==ENV_VALID);
 reset();missing=1;assert(env_mtd_load()==-ENODEV && defaults==1 && refs==0);
 reset();probe_error=-EIO;assert(env_mtd_load()==-EIO && defaults==1 && refs==0);
 reset();mode=1;assert(env_mtd_load()==-EIO && reads==1 && refs==0);
 reset();mode=2;assert(env_mtd_load()==0 && refs==0);
 reset();mode=3;assert(env_mtd_load()==0 && imports==1 && refs==0);
 reset();mode=4;assert(env_mtd_load()==-EBADMSG && imports==0 && defaults==1 && refs==0);
 reset();storage[100]^=1;assert(env_mtd_load()==-ENOMSG && defaults==1 && gd->env_valid==ENV_INVALID);
 reset();bad=1;assert(env_mtd_load()==-ENOSPC && reads==0 && refs==0);
 reset();bad_error=1;assert(env_mtd_load()==-EIO && reads==0 && refs==0);
 reset();flash.size--;assert(env_mtd_load()==-ENOSPC && reads==0 && refs==0);
 reset();flash.flags=0;assert(env_mtd_save()==-EROFS && erases==0 && writes==0 && refs==0);
 reset();enforce_board_mapping=1;flash.offset=0x200000;
 assert(env_mtd_save()==-EINVAL && erases==0 && writes==0 && refs==0);
 flash.offset=0x100000;
 reset();assert(env_mtd_save()==0 && erases==8 && writes==512 && refs==0);
 reset();mode=5;assert(env_mtd_save()==-EIO && writes==1 && refs==0);
 reset();bad=1;assert(env_mtd_save()==-ENOSPC && erases==0 && writes==0 && refs==0);
 reset();assert(env_mtd_erase()==0 && erases==8 && writes==0 && refs==0);
 puts("PASS production MTD env: load/CRC/ECC/short/zero/bad-block/bounds/ownership/save/readback on host arrays");
}
'''
# The libc loff_t typedef is already present on some hosts; use its definition.
prefix = prefix.replace('typedef long long loff_t;\n', '')
with tempfile.TemporaryDirectory(prefix='env-mtd-test-') as temp:
    c=Path(temp)/'test.c';exe=Path(temp)/'test'
    c.write_text(prefix+body+test)
    subprocess.run(['cc','-O1','-g','-fsanitize=address,undefined',
                    '-fno-omit-frame-pointer',str(c),'-lz','-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)

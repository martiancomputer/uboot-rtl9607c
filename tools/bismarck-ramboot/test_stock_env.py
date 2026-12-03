from pathlib import Path
import subprocess,tempfile
s=(Path(__file__).resolve().parents[2] / 'board/realtek/phoebus/stock-boot.c').read_text()
f=s[s.index('static const char *stock_value'):s.index('static int stock_environment')]
prefix='#include <assert.h>\n#include <stdint.h>\n#include <stdlib.h>\n#include <stdio.h>\n#include <string.h>\ntypedef unsigned char u8;\n#define STOCK_ENV_SIZE 1048576\n'
test=r'''
int main(void) {
 u8 *p=malloc(STOCK_ENV_SIZE); assert(p); memset(p,255,STOCK_ENV_SIZE);
 const char fixture[]="tp_boot_idx=1\0bootargs=console=ttyS0,115200\0\0"; memcpy(p+4,fixture,sizeof(fixture));
 assert(!strcmp(stock_value(p,"tp_boot_idx"),"1"));
 assert(!strcmp(stock_value(p,"bootargs"),"console=ttyS0,115200"));
 assert(!stock_value(p,"missing"));
 memset(p+4,'A',STOCK_ENV_SIZE-4); assert(!stock_value(p,"bootargs"));
 p[STOCK_ENV_SIZE-1]=0; assert(!stock_value(p,"bootargs"));
 memset(p+4,0,STOCK_ENV_SIZE-4); assert(!stock_value(p,"tp_boot_idx"));
 free(p); puts("Production stock environment parser passed ASan/UBSan");
}
'''
with tempfile.TemporaryDirectory() as d:
 c=Path(d)/'test.c';c.write_text(prefix+f+test);exe=Path(d)/'test'
 subprocess.run(['cc','-O1','-g','-fsanitize=address,undefined',str(c),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)

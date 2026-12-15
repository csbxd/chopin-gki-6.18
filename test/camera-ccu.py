"""Run the driver firmware verifier on a private stock copy and altered in-memory samples."""
import argparse
from pathlib import Path
import subprocess
import tempfile

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('firmware',type=Path)
args=parser.parse_args()
src=(Path(__file__).resolve().parents[1]/'chopin/chopin-cam-ccu.h').read_text()
code=r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/sha.h>
#define SHA256_DIGEST_SIZE SHA256_DIGEST_LENGTH
typedef uint8_t u8;
typedef uint32_t u32;
struct firmware {size_t size;u8 *data;};
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define sha256(data,len,digest) SHA256(data,len,digest)
static uint16_t get_unaligned_le16(const u8 *p){return p[0]|((u32)p[1]<<8);}
static u32 get_unaligned_le32(const u8 *p){return get_unaligned_le16(p)|((u32)get_unaligned_le16(p+2)<<16);}
''' + src[src.index('struct ccu_segment {'):src.index('struct cam_control {')]
code += src[src.index('static int ccu_verify_blob('):src.index('static void ccu_free_fw(')]
code += r'''
int main(int argc,char **argv){
 FILE *file=fopen(argv[1],"rb");assert(file);
 struct firmware f={.size=2654760,.data=malloc(2654760)};
 assert(f.data&&fread(f.data,1,f.size,file)==f.size&&fgetc(file)==EOF);fclose(file);
 assert(ccu_verify_blob(&f)==0);
 f.size--;assert(ccu_verify_blob(&f)==-ENOEXEC);f.size++;
 for(size_t i=0;i<180;i++){
  f.data[i]^=1;assert(ccu_verify_blob(&f));f.data[i]^=1;
 }
 for(size_t i=0;i<4;i++){
  size_t j=ccu_sections[i].offset;
  f.data[j]^=1;assert(ccu_verify_blob(&f)==-EBADMSG);f.data[j]^=1;
 }
 assert(ccu_verify_blob(&f)==0);
 free(f.data);
 puts("Verified paired firmware, rejected truncation, 180 header changes and four altered segments");
}
'''
with tempfile.TemporaryDirectory() as temp:
    exe=Path(temp)/'ccu'
    subprocess.run(['cc','-Wall','-Werror','-O2','-fsanitize=undefined','-xc','-',
                    '-lcrypto','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe,args.firmware],check=True)

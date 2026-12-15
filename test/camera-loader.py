"""Run firmware staging and halted SRAM readback against simulated memory."""
from pathlib import Path
import subprocess
import tempfile

folder=Path(__file__).resolve().parents[1]/'chopin'
loader=(folder/'chopin-ccu-loader.h').read_text()
ccu=(folder/'chopin-cam-ccu.h').read_text()
code=r'''
#include <stdio.h>
#include <stdint.h>
#include <errno.h>
#include <assert.h>
#include <string.h>
#include <stdbool.h>
typedef uint8_t u8;
typedef uint32_t u32;
#define __iomem
#define SZ_128K (128U<<10)
#define SZ_4M (4U<<20)
#define DMA_BIDIRECTIONAL 0
#define BIT(n) (1U<<(n))
#define IS_ALIGNED(x,n) (!((x)&((n)-1)))
struct camera_mapping {int n;};
struct dma_buf {u32 size;int refs;};
struct firmware {const u8 *data;};
struct iosys_map {void *vaddr;bool is_iomem;};
struct cam {int top;bool fault;};
struct receiver {struct cam *cam;void *raw;u32 *cg;};
struct cam_control {struct receiver *r;int refs;bool verified;const struct firmware *fw;};
static u8 fwbytes[2654760],payload[1<<23];
static u32 regs[1024],dmem[32768],pmem[32768],gate;
static int err,accesses;
static u32 readl(void *p){return *(u32*)p;}
static void writel(u32 v,void *p){
 assert(!(gate&BIT(13)));
 if(p==regs&&err==12)return;
 if(p==pmem&&err==21)v++;
 if(p==dmem&&err==23)v++;
 *(u32*)p=v;
}
static int raw_clk(u32 *g,u32 mask,bool enabled){
 assert(mask==BIT(13)&&g==&gate);
 if(enabled)gate&=~mask;else gate|=mask;
 return 0;
}
static int raw_display_check(void *p,bool live){return !live;}
static int regmap_read(int m,u32 offset,u32*value){assert(offset==0x30);*value=8U<<24;return 0;}
static u32 get_unaligned_le32(const u8 *p){return p[0]|p[1]<<8|p[2]<<16|((u32)p[3]<<24);}
#define readl_poll_timeout(p,v,ok,gap,limit) ({v=readl(p);(ok)?0:-ETIMEDOUT;})
#define udelay(t) assert((t)<=100)
static int dma_buf_begin_cpu_access(struct dma_buf *b,int mode){assert(!accesses++);return 0;}
static int dma_buf_vmap_unlocked(struct dma_buf *b,struct iosys_map *m){
 assert(accesses==1);if(err==1)return -ENOMEM;
 m->vaddr=payload;m->is_iomem=(err==2);b->refs++;return 0;
}
static void dma_buf_vunmap_unlocked(struct dma_buf *b,struct iosys_map *m){assert(!--b->refs);}
static int dma_buf_end_cpu_access(struct dma_buf *b,int mode){assert(!b->refs&&!--accesses);return 0;}
''' + ccu[ccu.index('struct ccu_segment {'):ccu.index('struct cam_control {')]
code+=loader[loader.index('#define CCU_GATE'):loader.index('static void controller_drop_buf(')]
code+=loader[loader.index('static int controller_load_external('):loader.index('static int controller_load_trial(')]
code+=r'''
int main(void){
 struct cam camera={};struct receiver r={.cam=&camera,.cg=&gate};
 struct firmware fw={.data=fwbytes};
 struct cam_control c={.r=&r,.refs=3,.verified=true,.fw=&fw};
 struct dma_buf buf={.size=sizeof(payload)};
 struct control_core p={.c=&c,.regs=regs,.program=pmem,.data=dmem,.code={.buf=&buf}};
 for(int i=0;i<sizeof(fwbytes);i++)fwbytes[i]=i*13;
 for(err=0;err<=2;err++){
  assert((controller_load_external(&p)==0)==(err==0));assert(!accesses&&!buf.refs);
 }
 assert(p.payload==0x136c4+0x8ea40);
 assert(!memcmp(payload+0x100000,fwbytes+0x344,0x136c4));
 assert(!memcmp(payload+0x200000,fwbytes+0x13a08,0x8ea40));
 u32 tests[]={0,20,21,23};
 for(int i=0;i<4;i++){
  err=tests[i];gate=CCU_GATE;regs[0x28/4]=(err==20?0:CCU_HALTED);
  assert(!controller_clock(&p)&&p.awake);
  assert((controller_load_internal(&p)==0)==!err);
  if(!err)assert(p.loaded&&p.word_count==(0x290+0xd0d8)/4&&dmem[0xd0d4/4]==0);
  assert(!controller_power_off(&p)&&!p.awake&&!p.loaded&&!camera.fault&&gate==CCU_GATE);
 }
 gate=0;assert(controller_clock(&p)==-EBUSY);
 gate=CCU_GATE;c.refs=1;assert(controller_clock(&p)==-EHOSTDOWN);
 puts("CCU DDR, clock, halt, PMEM/DMEM readback, fault and release checks passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe=Path(tmp)/'loader'
    subprocess.run(['cc','-O2','-Wall','-Werror','-fsanitize=undefined','-fno-sanitize-recover=all',
                    '-xc','-','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe],check=True)

"""Run the K10A DIP idle table and address checks against memory-backed engines."""
from pathlib import Path
import runpy

here=Path(__file__).resolve()
api=runpy.run_path(str(here.with_name('camera-domain.py')))
folder=here.parents[1]/'chopin'
src=(folder/'chopin-cam-dip.h').read_text()
src=src.replace('#include "chopin-dip-settings.h"',(folder/'chopin-dip-settings.h').read_text())
code=r'''
#include <stdio.h>
#include <stdbool.h>
#include <assert.h>
#include <stdint.h>
#include <errno.h>
typedef uint32_t u32; typedef uint64_t u64;
#define guard(x) (void)
#define __iomem
#define BUILD_BUG_ON(x) _Static_assert(!(x),"invalid")
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define BIT(n) (1U<<(n))
#define lower_32_bits(v) ((u32)(v))
#define readl(p) (*(u32*)(p))
#define IMAGE_DOMAINS 0x3000U
#define IMAGE_GATES 5
struct miscdevice {int id;};
struct isp_island {void *cg,*core,*pwr;};
struct image_bus {struct isp_island unit[2];void *larb[2];bool verified;u32 active;};
struct cam_mdp {int post_refs;};
struct dma_buf {u32 size;};
struct cam_iova_item {struct dma_buf *buf;struct{u64 start;}map;u32 region;};
struct cam_heap {int map_lock;u32 map_count;struct cam_iova_item map_list[2];};
struct receiver {struct image_bus *images;struct cam_mdp *mdp;
 u32 owned_img,image_isolation[2];void *raw;struct cam_heap *heap;};
static bool domain_is(struct receiver *r,u32 mask,u32 value){return (r->owned_img&mask)==value;}
static int raw_display_check(void *r,bool b){return !b;}
static u32 engine[2][2048],larb[2][1024],writes;
static bool mismatch;
static void writel(u32 val,void *p){
 unsigned int id=(uintptr_t)p>=(uintptr_t)engine[1];
 uintptr_t offset=(uintptr_t)p-(uintptr_t)engine[id];
 ++writes;
 assert(offset>=0x218&&offset<=0x12f0&&offset!=0x1000&&!(offset%4));
 *(u32*)p=(mismatch&&!(writes&1))?~val:val;
}
''' + src[src.index('struct dip_setting {'):src.index('static int dip_trial(')]
code += src[src.index('static int dip_set_region('):src.index('static long dip_ioctl(')]
code += r'''
int main(void){
 struct cam_mdp m={.post_refs=3};
 struct image_bus b={.verified=true,.active=3};
 struct cam_heap h={};
 struct receiver r={.images=&b,.mdp=&m,.owned_img=0x3000,.heap=&h};
 struct dip_client c={.r=&r};
 u32 gates[2]={0,0},spm[2]={0xd,0xd};
 for(int i=0;i<2;i++){
  b.larb[i]=larb[i];larb[i][0x380/4]=0xaa01;
  b.unit[i]=(struct isp_island){.core=engine[i],.cg=gates+i,.pwr=spm+i};
 }
 assert(!dip_load(&c)&&c.matches==284&&c.equal==142&&writes==284);
 for(int i=0;i<2;i++){
  larb[i][0x380/4]=1;assert(dip_load(&c)==-EHOSTDOWN);larb[i][0x380/4]=0xaa01;
  spm[i]=0x1112;assert(dip_load(&c)==-EHOSTDOWN);spm[i]=0xd;
  gates[i]=1;assert(dip_load(&c)==-EHOSTDOWN);gates[i]=0;
  engine[i][0x1000/4]=1;assert(dip_load(&c)==-EBUSY);engine[i][0x1000/4]=0;
 }
 c.users=1;assert(dip_load(&c)==-EBUSY&&writes==284);
 assert(dip_restore(&c,1)==-EBUSY);c.verified=1;c.passed=c.matches;
 assert(dip_restore(&c,0)==-EINVAL&&dip_restore(&c,2)==-EINVAL);
 c.votes=1;assert(dip_restore(&c,5)==-EBUSY);c.votes=0;
 engine[0][0x1000/4]=1;assert(dip_restore(&c,5)==-EBUSY);engine[0][0x1000/4]=0;
 assert(!dip_restore(&c,1)&&c.resets==1&&c.restored==1&&writes==426);
 c.exposed=1;assert(dip_restore(&c,1)==-EBUSY&&writes==426);
 assert(!dip_restore(&c,5)&&c.resets==2&&c.restored==3&&writes==568);
 mismatch=1;assert(dip_restore(&c,5)==-EIO&&c.resets==2);
 c.users=0;assert(dip_restore(&c,5)==-EBUSY);
 mismatch=1;assert(dip_load(&c)==-EIO);
 struct dma_buf buffer={.size=65536};
 struct dip_region v={.kind=2,.low=0x14001000,.user=1};
 assert(dip_set_region(&c,&v)==-ENOENT);
 h.map_count=1;h.map_list[0].buf=&buffer;h.map_list[0].map.start=0x214000000ULL;
 assert(!dip_set_region(&c,&v)&&c.regions==2&&c.sizes[1]==61440&&c.offsets[1]==4096);
 v.low=0x14010000;assert(dip_set_region(&c,&v)==-ENOENT);
 v.kind=0;assert(dip_set_region(&c,&v)==-EINVAL);
 puts("Two ISP6s blocks, paired load, isolated restores, ownership and DMA bounds passed");
}
'''
api['run'](code)

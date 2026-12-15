"""Simulate the paired GCE-M selector and MDP clock ownership transitions."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
src = (root / 'chopin/chopin-cam-link.h').read_text()
src = src[src.index('struct preview_link'):src.index('static int preview_trial(')]
code = r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <errno.h>
typedef uint32_t u32;
#define __iomem
#define BIT(i) (1U<<(i))
#define GENMASK(h,l) ((UINT32_MAX>>(31-(h))) & (UINT32_MAX<<(l)))
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define readl_poll_timeout(p,v,good,gap,limit) ({(v)=readl(p);(good)?0:-ETIMEDOUT;})
struct cam {bool fault;};
struct image_bus {bool output_on;int output_count;u32 output_port;void *output_larb;};
struct receiver {struct cam *cam;struct image_bus *images;void *raw,*infra;};
static struct cam c;
static u32 mdp[1024],larb[1024],gce[4096],img[1024],tx[1024],rot[1024],infra[1024];
static u32 rot2[1024],rdma[1024];
static struct image_bus images={true,2,0xaa01,larb};
static struct receiver r={&c,&images,NULL,infra};
static int fail;
static struct {int event[1023];} chopin_gce_data={.event={
 [14]=272,[33]=291,[43]=33,[2]=258,[16]=274,[21]=305,[35]=289}};
static bool dip_powered(struct receiver *x){return x==&r;}
static int dip_idle(struct receiver *x){return fail==9?-EBUSY:0;}
static int raw_display_check(void *x,bool check){return fail==10?-EBUSY:0;}
static u32 readl(void *p){
 if(p==gce+0x64/4)return fail==11?22:gce[0x60/4]==291;
 return *(u32*)p;
}
static void writel(u32 v,void *p){
 if(p==infra+0x80/4){if(fail!=8)infra[0x90/4]|=v;return;}
 if(p==infra+0x84/4){if(fail!=1)infra[0x90/4]&=~v;return;}
 assert(p==gce+0x60/4 && (v==272||v==291||v==33||v==9||v==258||v==274||v==305||v==289));
 *(u32*)p=v;
}
static int raw_clk(void *p,u32 mask,bool on){
 int i=p==img?3:((u32*)p-mdp-0x100/4)/4;
 assert(i>=0&&i<4);
 if(on&&fail==2+i)return -ETIMEDOUT;
 if(!on&&fail==6)return -ETIMEDOUT;
 if(on)*(u32*)p&=~mask;
 else *(u32*)p|=mask;
 return 0;
}
''' + src + r'''
int main(void){
 struct preview_link l;
 int cases=0;
 for(int initial=0;initial<64;initial++)for(fail=0;fail<15;fail++){
  c.fault=false;
  l=(struct preview_link){.r=&r,.gce=gce};
  l.unit[0]=mdp;l.unit[17]=rot;l.unit[31]=tx;l.unit[34]=img;
  l.unit[19]=rot2;l.unit[3]=rdma;
  u32 start[4];
  for(int n=0;n<4;n++){
   start[n]=(initial&BIT(n)?link_masks[n]:0)|BIT(28);
   *(u32*)link_gate(&l,n)=start[n];
  }
  u32 old=BIT(24)|(initial&16?BIT(9):0)|(initial&32?BIT(27):0);
  infra[0x90/4]=old;
  larb[0x388/4]=fail==7?1:0xaa01;
  larb[0x384/4]=larb[0x38c/4]=0xaa01;
  gce[0x60/4]=9;gce[0x104/4]=fail==12;
  tx[0x20/4]=fail==13;rot[0x7c/4]=fail==14;
  int rc=preview_open(&l);
  if(!rc){
   assert(l.on&&!preview_state(&l));
   assert(preview_observe(&l)==(fail==11?-EIO:0));
   if(fail!=11)assert(l.pending==4&&l.paths==7);
   rc=preview_close(&l);
  }
  if(fail==6|| (fail==8 && (old&LINK_INFRA))){
   if(initial&15 || fail==8){assert(rc==-EIO&&c.fault&&l.on);continue;}
  }
  if(fail==0)assert(!rc);
  if(fail>=2&&fail<=5)assert(rc==-ETIMEDOUT);
  if(fail==12||fail==13||fail==14)assert(rc==-EBUSY);
  assert(!l.on&&!c.fault&&gce[0x60/4]==9&&infra[0x90/4]==old);
  for(int n=0;n<4;n++)assert(*(u32*)link_gate(&l,n)==start[n]);
  cases++;
 }
 printf("%d restored clock/selector states and %d held power faults passed\n",cases,960-cases);
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

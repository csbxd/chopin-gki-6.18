"""Simulate the paired GCE-M selector and MDP/DIP clock ownership transitions."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
src = (root / 'chopin/chopin-cam-link.h').read_text()
src = src[src.index('#define MDP_UNIT_COUNT'):src.index('static int preview_trial(')]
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
struct image_bus {u32 output_on;int output_count;u32 output_port;void *output_larb[2];};
struct receiver {struct cam *cam;struct image_bus *images;void *raw,*infra;};
static struct cam c;
static u32 mdp[1024],larb2[1024],larb3[1024],gce[4096],img1[1024],img2[1024],tx[1024],infra[1024];
static u32 wrots[4][1024],rdmas[4][1024];
static struct image_bus images={3,2,0xaa01,{larb2,larb3}};
static struct receiver r={&c,&images,NULL,infra};
static int fail;
static struct {int event[1023];} chopin_gce_data={.event={
 [0 ... 11]=256, [12]=-14, [13]=-15, [14]=272, [15]=273, [16]=274, [17]=275,
 [18]=2, [19]=307, [20]=306, [21]=305, [22]=304, [23 ... 30]=292,
 [31]=-33, [32]=-34, [33]=291, [34]=290, [35]=289, [36]=288,
 [37]=-39, [38]=68, [39]=60, [40 ... 42]=-42,
 [43 ... 61]=33, [62 ... 63]=-64, [64]=55, [65]=23, [66 ... 69]=284,
 [70 ... 91]=33, [92]=-94, [93]=56, [94 ... 114]=1, [115]=-118, [116]=24, [117]=-120
}};
static bool dip_powered(struct receiver *x){return x==&r;}
static int dip_idle(struct receiver *x){return fail==10?-EBUSY:0;}
static int raw_display_check(void *x,bool check){return fail==11?-EBUSY:0;}
static u32 readl(void *p){
 if(p==gce+0x64/4)return fail==12?22:gce[0x60/4]==291;
 return *(u32*)p;
}
static void writel(u32 v,void *p){
 if(p==infra+0x80/4){if(fail!=9)infra[0x90/4]|=v;return;}
 if(p==infra+0x84/4){if(fail!=1)infra[0x90/4]&=~v;return;}
 assert(p==gce+0x60/4 && v<512);
 *(u32*)p=v;
}
static int raw_clk(void *p,u32 mask,bool on){
 int i=p==img1?3:p==img2?4:((u32*)p-mdp-0x100/4)/4;
 assert(i>=0&&i<5);
 if(on&&fail==2+i)return -ETIMEDOUT;
 if(!on&&fail==7)return -ETIMEDOUT;
 if(on)*(u32*)p&=~mask;
 else *(u32*)p|=mask;
 return 0;
}
''' + src + r'''
int main(void){
 struct preview_link l;
 int cases=0;
 assert(!mdp_event_allowed(18)&&!mdp_event_allowed(37)&&!mdp_event_allowed(38)&&!mdp_event_allowed(39));
 assert(mdp_event_allowed(14)&&mdp_event_allowed(33)&&mdp_event_allowed(43)&&mdp_event_allowed(34)&&mdp_event_allowed(36));
 for(int initial=0;initial<128;initial++)for(fail=0;fail<16;fail++){
  c.fault=false;
  l=(struct preview_link){.r=&r,.gce=gce};
  l.unit[0]=mdp;l.unit[31]=tx;l.unit[34]=img1;l.unit[38]=img2;
  for(int k=0;k<4;k++){l.unit[1+k]=rdmas[k];l.unit[17+k]=wrots[k];}
  u32 start[5];
  for(int n=0;n<5;n++){
   start[n]=(initial&BIT(n)?link_masks[n]:0)|(n?BIT(28):BIT(31));
   *(u32*)link_gate(&l,n)=start[n];
  }
  u32 old=BIT(24)|(initial&32?BIT(9):0)|(initial&64?BIT(27):0);
  infra[0x90/4]=old;
  for(int p=0;p<4;p++){
   larb2[0x380/4+p]=0xaa01;
   larb3[0x380/4+p]=0xaa01;
  }
  if(fail==8)larb3[0x38c/4]=1;
  gce[0x60/4]=9;gce[0x104/4]=fail==13;
  tx[0x20/4]=fail==14;wrots[3][0x7c/4]=fail==15;
  int rc=preview_open(&l);
  if(!rc){
   assert(l.on&&!preview_state(&l));
   assert(preview_observe(&l)==(fail==12?-EIO:0));
   if(fail!=12)assert(l.paths==100&&l.pending==1);
   rc=preview_close(&l);
  }
  if(fail==7||(fail==9&&(old&LINK_INFRA))){
   if((initial&31)||fail==9){assert(rc==-EIO&&c.fault&&l.on);continue;}
  }
  if(fail==0)assert(!rc);
  if(fail>=2&&fail<=6)assert(rc==-ETIMEDOUT);
  if(fail==13||fail==14||fail==15)assert(rc==-EBUSY);
  assert(!l.on&&!c.fault&&gce[0x60/4]==9&&infra[0x90/4]==old);
  for(int n=0;n<5;n++)assert(*(u32*)link_gate(&l,n)==start[n]);
  cases++;
 }
 printf("%d restored 5-group clock/selector/LARB2+3 states and %d held power faults passed\n",cases,2048-cases);
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

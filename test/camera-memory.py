"""Run MDP clock preparation against simulated handoff and bus states."""
from pathlib import Path
import runpy

path = Path(__file__).resolve()
fixture = runpy.run_path(str(path.with_name('camera-domain.py')))
src = (path.parents[1]/'chopin/chopin-cam-mdp.h').read_text()
code = fixture['stub'] + fixture['driver'] + fixture['tests'].split('int main(void)')[0]
code += r'''
#include <stddef.h>
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define usleep_range(a,b) (void)0
#define FIELD_GET(m,v) (((v)&(m))>>__builtin_ctz(m))
#define container_of(p,t,m) ((t *)((char *)(p)-offsetof(t,m)))
struct clk_hw {int idx;};
struct clk {struct clk_hw *hw;};
struct clk_ops {
 int (*prepare)(struct clk_hw*);
 void (*unprepare)(struct clk_hw*);
 unsigned long (*recalc_rate)(struct clk_hw*,unsigned long);
};
static unsigned mclk_parent_khz(struct cam *cam){return 2496000;}
static u32 mmsys[1024], pll[256], smi[1024], mmu[1024], arb[1024];
static int failed, calls;
static void write_gate(u32 mask,void *p){
 u32 *base[]={&mmsys[0x100/4],&mmsys[0x110/4],cg};
 for(int i=0;i<3;i++){
  if(p!=base[i]+1&&p!=base[i]+2)continue;
  assert(r.domain_owned && !cam.fault);
  if(i==0)assert(mask==BIT(31));
  if(i==1)assert(mask==BIT(8)||mask==BIT(12)||mask==BIT(1));
  if(i==2)assert(mask==BIT(0)||mask==BIT(2));
  if(calls++==failed)return;
  if(p==base[i]+1)base[i][0]|=mask;
  else base[i][0]&=~mask;
  return;
 }
 assert(!"unexpected clock register");
}
#define writel(v,p) write_gate(v,p)
'''
code += src[src.index('enum k10a_clock_id'):src.index('static int mdp_setup(')]
code += r'''
static int clk_prepare_enable(struct clk *c){return cam_gate_ops.prepare(c->hw);}
static void clk_disable_unprepare(struct clk *c){cam_gate_ops.unprepare(c->hw);}
'''
code += src[src.index('static void mdp_snapshot('):src.index('#include "chopin-cam-dma.h"')]
code += r'''
static struct cam_mdp m;
static struct clk clk[K10A_GATE_COUNT];
static void init_mdp(int mask){
 reset();
 const u32 masks[]={BIT(31),BIT(8),BIT(12),BIT(1),0,BIT(0)};
 failed=-1;calls=0;
 cam.pll=pll;
 r.proven=true;
 spm[0x34c/4]=0xd;
 infra[0x2d0/4]=63;
 pll[0x380/4]=1;pll[0x384/4]=23<<14;
 memset(mmsys,0,sizeof(mmsys));mmsys[0x100/4]=BIT(24);mmsys[0x110/4]=BIT(25);
 smi[0x220/4]=0x4514;mmu[0]=0;arb[0x380/4]=0;
 m=(struct cam_mdp){.r=&r,.mdp=mmsys,.common=smi,.iommu=mmu,.larb=arb};
 for(int i=0;i<K10A_GATE_COUNT;i++){
  struct cam_gate *g=m.gates+i;
  g->mask=masks[i];g->index=i;g->mdp=&m;g->clk=&clk[i];clk[i].hw=&g->hw;
  g->reg=i>=CAM_APB?cg:mmsys+(i==MDP_APB?0x100:0x110)/4;
  if(mask&BIT(i))*(u32*)g->reg|=g->mask;
  else *(u32*)g->reg&=~g->mask;
  assert(clk_prepare_enable(&clk[i])==-EHOSTDOWN);
 }
}
int main(void){
 for(int init=0;init<64;init++){
  init_mdp(init);
  u32 a=mmsys[0x100/4],b=mmsys[0x110/4],c=cg[0];
  assert(!mdp_wake(&m)&&m.stage==10&&m.bus==0x4514&&m.tvd_khz==598000);
  assert(m.enabled==6 && m.allowed && !m.preexisting && !m.port);
  assert(mdp_wake(&m)==-EBUSY);
  assert(!mdp_quiesce(&m)&&!cam.fault&&!m.allowed&&!r.domain_owned&&!m.enabled);
  assert(mmsys[0x100/4]==a && mmsys[0x110/4]==b && cg[0]==c);
 }
 for(int j=0;j<5;j++){
  init_mdp(63);failed=j;
  assert(mdp_wake(&m)==-ETIMEDOUT&&!m.allowed&&!r.domain_owned&&!m.enabled);
 }
 for(int j=0;j<5;j++){
  init_mdp(63);failed=j+5;
  assert(!mdp_wake(&m));
  assert(mdp_quiesce(&m)==-EIO && cam.fault);
 }
 for(int j=0;j<6;j++){
  init_mdp(63);
  switch(j){
   case 0:infra[0x220/4]=BIT(10);break;
   case 1:infra[0x2d0/4]|=BIT(18);break;
   case 2:infra[0xdc8/4]=BIT(9);break;
   case 3:infra[0xbb4/4]=BIT(20);break;
   case 4:pll[0x380/4]=0;break;
   case 5:spm[0x34c/4]=0x1112;break;
  }
  assert(mdp_wake(&m)==-EHOSTDOWN&&!r.domain_owned&&!m.allowed&&!calls);
 }
 printf("%d MDP clock handoff, timeout and isolation checks passed\n",tests);
}
'''
if __name__=='__main__':
    fixture['run'](code)

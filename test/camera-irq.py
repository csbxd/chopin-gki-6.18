"""Run ISP6s interrupt, reset, wake and clock lifetime code with simulated engines."""
from pathlib import Path
import runpy

here = Path(__file__).resolve()
api = runpy.run_path(str(here.with_name("camera-domain.py")))
src = (here.parents[1]/"chopin/chopin-cam-irq.h").read_text()
events=runpy.run_path(str(here.with_name('camera-event.py')))['fixture']
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t u32;
typedef int irqreturn_t;
#define IRQ_HANDLED 1
#define __iomem
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(x[0]))
#define BIT(i) (1U<<(i))
#define GENMASK(h,l) ((UINT32_MAX>>(31-(h))) & (UINT32_MAX<<(l)))
struct wakeup_source {int refs;};
struct cam {bool fault;int top;};
static int regmap_read(int t,u32 off,u32 *v){assert(off==0x30||off==0xf0);*v=0;return 0;}
struct cam_raw {bool routes_ok;u32 endpoints;};
struct cam_mdp {bool live;};
struct cam_heap {u32 clients;};
struct receiver {
 struct isp_interrupts *irq;
 struct cam *cam;
 struct cam_raw *raw;
 struct cam_mdp *mdp;
 struct cam_heap *heap;
 unsigned int isp_users;
 void *cg;
 bool held,armed;
};
static struct receiver r;
static struct cam c;
static struct cam_raw s;
static struct cam_mdp m;
static struct cam_heap heap;
static struct wakeup_source wake;
static u32 registers[11][8192],cg,enabled;
static int timeout,drop_clock,inject,tests,sticky,send_vs,ack_tg;
static u32 readl(void *p){assert(m.live);return *(u32*)p;}
static void writel(u32 value,void *p){
 assert(m.live && !(cg&0x1e08));
 for(int i=0;i<11;i++){
  u32 *dma=registers[i]+(i<3?0x14:0x10)/4;
  if(p==dma || (i<3 && p==dma+1)){
   assert(!enabled || (i<3&&registers[i][0x4000/4]==0x2fffffff&&
                       !(registers[i][0x1f00/4]&1)&&!(registers[i][0x1f04/4]&1)));
   if(i>=3)assert(value==(*(u32*)p&~16U));
   else assert(!value);
   *(u32*)p=value;
   return;
  }
  for(int j=0;j<(i<3?6:1);j++){
   if(p!=registers[i]+(i<3?0x100+j*0x10:0x18)/4)continue;
   assert(!enabled && value==0);*(u32*)p=0;return;
  }
  u32 *tg=registers[i]+(i<3?0x1f00:0x130)/4;
  if(enabled&&i<3&&p==tg+1){
   assert(enabled==0x7ff&&value==(*(u32*)p&~1U));
   if(send_vs)tg[15]=0x100;
   *(u32*)p=value;return;
  }
  if(p==tg||p==tg+1){
   assert(!enabled&&value==(*(u32*)p&~1U));
   *(u32*)p=value;return;
  }
  u32 *reg=registers[i]+(i<3?0x7c:0x20)/4;
  if(reg!=p)continue;
  assert(value==0||value==1||value==4);
  if(value==4){
   assert(*reg==3);
   if(ack_tg&&i<3&&!(tg[0]&1)&&!(tg[1]&1))tg[15]=0x100;
  }
  *reg=(value==1&&timeout!=i)?3:(!value&&sticky?2:value);
  return;
 }
 assert(!"unrecognized reset");
}
#define readl_poll_timeout(p,v,ok,gap,limit) ({assert((limit)==5000||(limit)==256000);(v)=readl(p);(ok)?0:-ETIMEDOUT;})
#define atomic_read(p) (*(p))
static void __pm_stay_awake(struct wakeup_source *w){assert(!w->refs++);}
static void __pm_relax(struct wakeup_source *w){assert(!--w->refs);}
static int raw_clk(void *p,u32 mask,bool on){
 assert(m.live && !(mask&~0x1e08U) && p==&cg && !enabled);
 if(on)cg&=~mask;else cg|=mask;
 return drop_clock==(on?1:2)?-ETIMEDOUT:0;
}
static void enable_irq(int i){assert(m.live&&!cg&&!(enabled&BIT(i)));enabled|=BIT(i);}
static void disable_irq(int i){assert(m.live&&!cg&&(enabled&BIT(i)));enabled&=~BIT(i);}
static bool display_bus_ready(struct cam_mdp *b){return b->live;}
static int raw_display_check(struct cam_raw *raw,bool a){return !a||!m.live;}
static int raw_session_start(struct cam_raw *raw,bool t){
 assert(!t && !raw->endpoints && !m.live);m.live=true;raw->endpoints=15;return 0;
}
static int raw_session_stop(struct cam_raw *raw){
 assert(m.live&&!enabled&&!c.fault);m.live=false;raw->endpoints=0;return 0;
}
#undef BIT
''' + events + src[src.index('#define K10A_CAMSV_GATES'):src.index('static void isp_drop_wake(')] + r'''
static struct isp_interrupts hw;
static void usleep_range(int a,int b){
 assert(m.live&&enabled==0x7ff&&a<b);
 if(inject>=0)assert(isp_legacy_irq(inject,&hw.source[inject])==IRQ_HANDLED);
}
''' + src[src.index('static bool isp_tg_idle('):src.index('static int isp_irq_stats(')] + r'''
static void init(void){
 tests++;timeout=inject=-1;sticky=drop_clock=0;enabled=0;cg=0x1e08;
 c.fault=false;m.live=false;wake.refs=0;
 memset(&hw,0,sizeof(hw));memset(registers,0,sizeof(registers));
 r=(struct receiver){.irq=&hw,.cg=&cg,.cam=&c,.heap=&heap,.raw=&s,.mdp=&m};
 s=(struct cam_raw){.routes_ok=true};
 hw.installed=0x7ff;hw.wake=&wake;
 for(int i=0;i<11;i++){
  hw.source[i]=(struct isp_source){.base=registers[i],.irq=i,.sv=i>=3};
  registers[i][(i<3?0x1f3c:0x16c)/4]=0x100;
 }
}
static void released(void){
 assert(!enabled&&!m.live&&!s.endpoints&&!hw.active&&!hw.access&&!c.fault&&cg==0x1e08&&!hw.cg);
}
int main(void){
 (void)isp_event_consume;
 init();
 assert(isp_irq_open(&r,false)==-EHOSTDOWN);
 assert(!isp_irq_trial(&r)&&hw.checked&&hw.resets==11&&hw.reset_mask==0x7ff);released();
 assert(isp_irq_trial(&r)==-EBUSY);
 assert(!raw_session_start(&s,false)&&!isp_irq_open(&r,false));
 assert(hw.active==0x7ff&&hw.access);
 assert(isp_wake_change(&hw,2)==-EINVAL);
 assert(!isp_wake_change(&hw,1)&&!isp_wake_change(&hw,1)&&wake.refs==1);
 assert(!isp_wake_change(&hw,0)&&wake.refs==1);
 for(int i=0;i<11;i++){
  int count=i<3?6:1;
  for(int j=0;j<count;j++)registers[i][(i<3?0x104+j*16:0x1c)/4]=BIT(j);
  assert(isp_legacy_irq(i,&hw.source[i])==IRQ_HANDLED);
  for(int j=0;j<count;j++)assert(hw.source[i].status[j]==BIT(j));
 }
 r.isp_users=1;assert(isp_irq_close(&r)==-EBUSY && enabled==0x7ff);r.isp_users=0;
 assert(!isp_irq_close(&r)&&!wake.refs&&hw.closed==0x7ff&&hw.observed==0x7ff&&!hw.unexpected);
 assert(!raw_session_stop(&s));released();
 for(int i=0;i<11;i++){
  init();timeout=i;assert(isp_irq_trial(&r)==-ETIMEDOUT&&!hw.checked);released();
  init();inject=i;assert(isp_irq_trial(&r)==-EIO&&!hw.checked&&hw.unexpected==1);released();
  init();registers[i][(i<3?0x1f00:0x130)/4]=1;
  assert(isp_irq_trial(&r)==-EBUSY&&!hw.resets);released();
  init();registers[i][(i<3?0x100:0x18)/4]=1;
  assert(isp_irq_trial(&r)==-EBUSY&&hw.enabled==BIT(i));released();
  init();assert(!isp_irq_trial(&r)&&!raw_session_start(&s,false)&&!isp_irq_open(&r,false));
  registers[i][(i<3?0x1f04:0x134)/4]|=1;
  registers[i][(i<3?0x1f00:0x130)/4]|=3;
  registers[i][(i<3?0x110:0x18)/4]=0x10001;
  registers[i][(i<3?0x14:0x10)/4]=0x50000010;
  assert(isp_idle_reset(&hw,i)==-EBUSY);
  assert(hw.rejected_tg==BIT(i)&&hw.rejected_mode&&hw.rejected_vf);
  assert(!isp_irq_close(&r)&&hw.drained_vf==BIT(i)&&hw.drained_tg==BIT(i)&&!hw.busy);
  assert(hw.masked==BIT(i)&&!isp_pending_enable(&hw.source[i]));
  assert(hw.dma_clear==BIT(i)&&isp_source_idle(&hw.source[i]));
  assert(registers[i][(i<3?0x1f00:0x130)/4]==2);
  assert(!raw_session_stop(&s));released();
  init();assert(!isp_irq_trial(&r)&&!raw_session_start(&s,false)&&!isp_irq_open(&r,false));
  registers[i][(i<3?0x1f3c:0x16c)/4]=0x200;
  assert(isp_irq_close(&r)==-EIO&&c.fault&&m.live&&s.endpoints==15&&!enabled);
  assert(hw.busy==BIT(i));
 }
 for(int i=0;i<3;i++){
  for(ack_tg=0;ack_tg<2;ack_tg++){
   init();assert(!isp_irq_trial(&r)&&!raw_session_start(&s,false)&&!isp_irq_open(&r,false));
   registers[i][0x1f3c/4]=0x200;
   assert(isp_vf_drain(&hw,i)==-ETIMEDOUT&&hw.vf_timeout==BIT(i));
   if(ack_tg){
    assert(!isp_idle_reset(&hw,i)&&hw.latched==BIT(i));
    assert(isp_tg_idle(&hw.source[i])&&!isp_irq_close(&r)&&!raw_session_stop(&s));released();
   }else{
    assert(isp_irq_close(&r)==-EIO&&c.fault&&m.live&&hw.latched==BIT(i));
   }
  }
  ack_tg=0;
  init();assert(!isp_irq_trial(&r)&&!raw_session_start(&s,false)&&!isp_irq_open(&r,false));
  registers[i][0x1f00/4]=1;registers[i][0x1f3c/4]=0x100;
  assert(!isp_vf_drain(&hw,i)&&hw.vf_idle==BIT(i));
  assert(!isp_idle_reset(&hw,i)&&hw.prepared==1);
  registers[i][0x14/4]=1;
  assert(isp_idle_reset(&hw,i)==-EBUSY&&hw.prepared==1);
  registers[i][0x1f00/4]=0;registers[i][0x4000/4]=0x2fffffff;
  assert(!isp_idle_reset(&hw,i)&&hw.dma_clear==BIT(i));
  assert(!isp_irq_close(&r)&&!raw_session_stop(&s));released();
  for(send_vs=0;send_vs<=1;++send_vs){
   init();assert(!isp_irq_trial(&r)&&!raw_session_start(&s,false)&&!isp_irq_open(&r,false));
   registers[i][0x1f04/4]=0x401;registers[i][0x1f3c/4]=0x300;
   isp_stop_input(&r);
   assert(hw.pre_vf==BIT(i)&&hw.pre_state==3&&registers[i][0x1f04/4]==0x400);
   if(send_vs){
    assert(hw.pre_idle==BIT(i)&&!hw.pre_busy&&hw.pre_after==1);
    assert(!isp_irq_close(&r)&&!raw_session_stop(&s));released();
   }else{
    assert(hw.pre_busy==BIT(i)&&!hw.pre_idle&&hw.pre_after==3);
    assert(isp_irq_close(&r)==-EIO&&c.fault&&m.live);
   }
  }
 }
 init();drop_clock=1;assert(isp_irq_trial(&r)==-ETIMEDOUT);released();
 init();drop_clock=2;assert(isp_irq_trial(&r)==-EIO&&c.fault&&m.live);
 init();sticky=1;assert(!isp_irq_trial(&r)&&hw.final==2&&hw.ack==3&&!hw.phase);released();
 for(int i=3;i<11;++i){
  init();registers[i][0x10/4]=BIT(4);
  assert(isp_irq_trial(&r)==-EBUSY && hw.sv_dma==BIT(i-3));released();
  init();registers[i][0x10/4]=BIT(0)|BIT(8);
  assert(!isp_irq_trial(&r)&&hw.sv_module==257&&!hw.sv_dma);released();
  init();registers[i][0x16c/4]=0x200;
  assert(isp_irq_trial(&r)==-EBUSY && hw.sv_state==3);released();
 }
 printf("%d reset, power and interrupt cases tested across all 11 engines\n",tests);
}
'''
api["run"](code)

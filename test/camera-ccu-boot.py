"""Run the controller, mailbox and teardown code on an isolated register model."""
from pathlib import Path
import runpy

here=Path(__file__).resolve()
boot=(here.parents[1]/'chopin/chopin-ccu-boot.h').read_text()
run=runpy.run_path(str(here.with_name('camera-domain.py')))['run']
code=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#define __iomem
#define BIT(n) (1U<<(n))
#define SZ_1M (1U<<20)
#define CCU_HALTED BIT(8)
#define CCU_CACHE_WINDOW 0x10000000U
#define CCU_LOCAL_HOLD BIT(16)
#define CCU_RUN_HANDSHAKE BIT(4)
#define CCU_INFO(n) (0x80+4*(n))
#define READ_ONCE(x) (x)
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define atomic_set(p,v) (*(p)=(v))
#define wake_up_interruptible_all(p) (++*(p))
typedef int wait_queue_head_t;
typedef int atomic_t;
#define WRITE_ONCE(x,v) ((x)=(v))
#define lower_32_bits(x) ((uint32_t)(x))
#define IRQ_HANDLED 1
#define wmb() ((void)0)
typedef uint32_t u32; typedef int irqreturn_t;
struct controller_buffer {void *buf; struct {uint64_t start;} mapping;};
struct camera {bool fault;};struct receiver {struct camera *cam;};
struct cam_control {struct receiver *r;};
struct control_core {
 struct cam_control *c;void *regs,*data;bool checked,loaded;struct controller_buffer code;u32 reset;
};
static u32 regs[1024],ram[32768];static int err,active;
static bool controller_powered(struct control_core *p){return true;}
static void controller_write_reset(struct control_core *p,u32 v){p->reset=v;}
static void enable_irq(int i){assert(!active++);}
static void disable_irq(int i){assert(!--active);}
static void usleep_range(int a,int b){assert(a<b);}
static u32 readl(void *reg){return *(u32*)reg;}
static void writel(u32 val,void *reg){
 *(u32*)reg=val;
 if(reg==regs+0x24/4&&val==0x10&&err!=1){
  regs[0x28/4]=0x10;
  if(err!=2)regs[CCU_INFO(8)/4]=0xffff0000;
  regs[CCU_INFO(0)/4]=err==3?0x20000:0x3c00;
  regs[CCU_INFO(1)/4]=0x3d00;
 }
 if(reg==regs+CCU_INFO(8)/4&&val==0&&err!=4){
  regs[CCU_INFO(8)/4]=0xffff00a5;
  ram[0]=0x80003e00;ram[1]=0x80005200;
  ram[2]=0x3e00;ram[3]=0x5200;ram[4]=err==5?0x80:0xce88;
 }
 if(reg==regs+0x3c/4&&err!=6)regs[0x28/4]=0x100;
}
#define readl_poll_timeout(p,v,ok,gap,limit) ({v=readl(p);(ok)?0:-ETIMEDOUT;})
''' + boot[boot.index('#define CCU_RX_RING'):boot.index('static int controller_boot_trial(')]
code+=r'''
int main(void){
 struct camera camera={};struct receiver receiver={.cam=&camera};
 struct cam_control control={.r=&receiver};
 struct ccu_run_buffer a={.ctrl=0x47000000,.ref=0x47800000,.ref_mb=4,.backup=0x47200000};
 for(err=0;err<=6;err++){
  memset(ram,0,sizeof(ram));memset(regs,0,sizeof(regs));regs[0x28/4]=0x100;regs[3]=64;
  struct control_core p={.c=&control,.regs=regs,.data=ram,.loaded=true,.checked=true,
   .code={.buf=ram,.mapping={.start=0x243800000ULL}}};
  struct ccu_service s={.core=&p};
  int rc=controller_handshake(&s,&a);
  if(err>0&&err<6)assert(rc<0&&!s.booted);
  else {
   assert(!rc&&s.booted==1&&s.entered==1&&s.ack==3&&s.live&&active);
   u32 *rx=ram+CCU_RX_RING/4;
   rx[1]=1;
   assert(controller_irq(1,&s)==IRQ_HANDLED&&rx[0]==1&&s.messages==1);
   assert(s.notice[0].posted==4&&s.notice[0].wait==1);
   rx[1]=8;
   assert(controller_irq(1,&s)==IRQ_HANDLED&&rx[0]==1&&s.messages==1&&s.invalid==1);
  }
  assert(controller_stop_run(&s)==(err==6?-ETIMEDOUT:0));
  assert(!s.live&&!active&&s.leaves==1&&p.reset==CCU_LOCAL_HOLD);
 }
 (void)usleep_range;
 puts("CCU boot handshake, ring ownership, invalid offsets, stop and timeouts passed");
}
'''
run(code)

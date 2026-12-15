"""Simulate OV mode selection, the physical test-pattern gate and standby return."""
from pathlib import Path
import runpy

here=Path(__file__).resolve()
root=here.parents[1]/'chopin'
run=runpy.run_path(str(here.with_name('camera-domain.py')))['run']
code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;typedef uint16_t u16;typedef uint32_t u32;
#define BIT(x) (1U<<(x))
#define __user
#define max_t(t,x,y) ((t)(x)>(t)(y)?(t)(x):(t)(y))
#define min_t(t,x,y) ((t)(x)<(t)(y)?(t)(x):(t)(y))
#define clamp_t(t,x,a,b) min_t(t,b,max_t(t,a,x))
#define get_user(v,p) ((p)?((v)=*(p),0):-EFAULT)
#define u64_to_user_ptr(x) ((void *)(uintptr_t)(x))
#define KD_SET_HDR 3080
#define KD_SET_PDAF 3093
#define KD_EXPOSURE 3004
struct camera_feature {u32 slot,number;uintptr_t result,size;};
struct sensor_timing {u32 period;};
static struct sensor_timing sensor_modes[2][20];
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define __user
#define usleep_range(lo,hi) assert((lo)<(hi))
struct file {int unused;};
struct i2c_client {int addr,adapter;};
struct i2c_msg {int addr,len;u8 *buf;};
struct attempt {struct i2c_client *chip;};
struct cam {int fault;};
struct ov_request {u32 slot,scenario;};
struct cam_raw {u32 endpoints;};
struct cam_mdp {bool pm_on;};
struct receiver {
 struct cam *cam;struct cam_raw *raw;struct cam_mdp *mdp;
 struct file *owner;struct attempt *held;
 bool chart,live,streaming,domain_owned,isp_enabled,mode_set,armed;
 int held_slot,scenario[2],stream_on,stream_off,width,height,controls,mode_writes,output_error;
 u32 visible;
 u32 exposures,gains,last_control,frame_lines;
 u32 pdaf_mode,pdaf_calls,output_step,output_reg,expected,observed;
};
static int copy_from_user(void *dst,const void *src,size_t len){if(!src)return -1;memcpy(dst,src,len);return 0;}
static bool sen_live(struct receiver *r){return r->domain_owned;}
static u8 bank[65536];static int error,chart_reg,chart_value;
static int drains;
static void isp_stop_input(struct receiver *r){assert(r->streaming&&bank[0x100]);drains++;}
static int ov_setting(struct attempt *a,u32 v){
 assert((v>>8)!=0x100);
 if((v>>8)==error)return -EREMOTEIO;
 bank[v>>8]=v;return 0;
}
static int ov_read(struct attempt *a,u16 reg,u8 *value){*value=bank[reg];return 0;}
static int i2c_transfer(int bus,struct i2c_msg *msg,int n){
 assert(bus==8&&msg->addr==0x10&&msg->len==3&&n==1);
 assert(msg->buf[0]==1&&msg->buf[1]==0);
 if(msg->buf[2])assert(bank[chart_reg]==chart_value);
 bank[0x100]=msg->buf[2];return 1;
}
'''
tables=(root/'chopin-ov-modes.h').read_text().replace('#include "chopin-sensor-modes.h"',
                                                    (root/'chopin-sensor-modes.h').read_text())
code+=(root/'chopin-cam-preview.h').read_text().replace('#include "chopin-ov-modes.h"',tables)
code+=r'''
int main(void){
 struct file owner={0},other={0};
 struct i2c_client client={.addr=0x10,.adapter=8};struct attempt a={&client};
 struct cam c={};struct cam_raw raw={15};struct cam_mdp m={true};
 struct receiver r={.cam=&c,.raw=&raw,.mdp=&m,.owner=&owner,.held=&a,.visible=3,
                    .domain_owned=true,.isp_enabled=true,.armed=true};
 struct ov_request q={};
 assert(ov_control(&r,&owner,&q)==-EHOSTDOWN);
 assert(ov_change_stream(&r,&owner,0,true)==-EOPNOTSUPP);
 r.chart=true;
 assert(ov_control(&r,&other,&q)==-EACCES);
 error=0x50c1;assert(ov_control(&r,&owner,&q)==-EREMOTEIO&&!bank[0x100]);error=0;
 for(q.slot=0;q.slot<2;q.slot++){
  chart_reg=q.slot?0x5081:0x50c1;
  chart_value=q.slot?9:1;
  r.held_slot=q.slot;
  u32 bytes=8,amount=101;
  struct camera_feature f={q.slot,3004,(uintptr_t)&amount,(uintptr_t)&bytes};
  sensor_modes[q.slot][0].period=(q.slot?3704U:3636U)<<16;
  r.scenario[q.slot]=0;
  assert(ov_set_control(&r,&other,&f)==-EACCES);
  assert(!ov_set_control(&r,&owner,&f));
  assert(bank[0x3502]==(q.slot?101:100)&&bank[0x3208]==(q.slot?0xa0:0xa1));
  f.number=3006;amount=1024;
  assert(!ov_set_control(&r,&owner,&f));
  assert(bank[0x3508]==0xf&&bank[0x3509]==0x80&&bank[0x350a]==1);
  amount=64;assert(!ov_set_control(&r,&owner,&f)&&bank[0x3508]==1&&!bank[0x3509]);
  amount=0;f.number=3080;assert(!ov_set_control(&r,&owner,&f));
  amount=1;assert(ov_set_control(&r,&owner,&f)==-EOPNOTSUPP);
  f.number=3093;bytes=1;assert(ov_set_control(&r,&owner,&f)==-EFAULT);
  bytes=2;assert(ov_set_control(&r,&owner,&f)==(q.slot?-EOPNOTSUPP:0));
  amount=0;assert(!ov_set_control(&r,&owner,&f)&&!r.pdaf_mode);
  for(q.scenario=0;q.scenario<11;q.scenario++){
   if(!ov_modes[q.slot][q.scenario].regs){assert(ov_control(&r,&owner,&q)==-EINVAL);continue;}
   assert(!ov_control(&r,&owner,&q)&&r.mode_set&&r.width>0&&r.height>0);
   assert(!bank[0x100]&&bank[chart_reg]==chart_value);
   if(!q.scenario)assert(r.width==(q.slot?2304:4624)&&r.height==(q.slot?1728:3472));
   bank[chart_reg]=0;assert(ov_change_stream(&r,&owner,q.slot,true)==-EIO&&!r.streaming);
   assert(r.output_step==6&&r.output_reg==chart_reg&&r.expected==chart_value&&r.observed==0);
   bank[chart_reg]=chart_value;m.pm_on=false;
   assert(ov_change_stream(&r,&owner,q.slot,true)==-EHOSTDOWN&&!bank[0x100]);m.pm_on=true;
   assert(!ov_change_stream(&r,&owner,q.slot,true)&&bank[0x100]&&r.streaming);
   assert(ov_control(&r,&owner,&q)==-EBUSY);
   assert(!ov_finish_output(&r)&&!bank[0x100]&&!r.streaming&&!r.mode_set);
  }
 }
 assert(r.stream_on==18&&r.stream_off==18&&r.mode_writes==18&&drains==18);
 assert(r.exposures==2&&r.gains==4);
 r.chart=false;r.live=true;
 for(q.slot=0;q.slot<2;q.slot++){
  chart_reg=q.slot?0x5081:0x50c1;
  chart_value=0;
  r.held_slot=q.slot;
  q.scenario=0;
  assert(!ov_control(&r,&owner,&q)&&r.mode_set&&bank[chart_reg]==0);
  assert(!ov_change_stream(&r,&owner,q.slot,true)&&bank[0x100]&&r.streaming);
  assert(!ov_finish_output(&r)&&!bank[0x100]&&!r.streaming&&!r.mode_set);
 }
 puts("18 chart + live front/rear scenarios, start/stop balance and pattern checks passed");
}
'''
run(code)

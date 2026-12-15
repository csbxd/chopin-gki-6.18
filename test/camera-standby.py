"""Run real OV standby and recovery paths with errors at every I2C transfer."""
from pathlib import Path
import runpy

path = Path(__file__).resolve()
fixture = runpy.run_path(str(path.with_name('camera-id.py')))
board = path.parents[1] / 'chopin'
receiver = (board / 'chopin-receiver.h').read_text()
receiver = receiver.replace('#include "chopin-cam-preview.h"',
                            'static int ov_finish_output(struct receiver *r){return 0;}')
code = fixture['code'].split('static int i2c_transfer(int bus')[0]
code += (board / 'chopin-sensor-standby.h').read_text()
code += r'''
#include <stdlib.h>
#define GFP_KERNEL 0
#define kmalloc(sz,flags) malloc(sz)
#define kzalloc(sz,flags) calloc(1,sz)
#define kfree(ptr) free(ptr)
#define kfree_sensitive(ptr) free(ptr)
#define lockdep_assert_held(m) ((void)(m))
static void *memchr_inv(u8 *v,int byte,int n){
 for(int i=0;i<n;i++)if(v[i]!=byte)return v+i;
 return NULL;
}
struct file {int id;};
struct receiver {
 struct cam *cam;
 struct file *owner;
 struct attempt *held;
 u32 init_calls,standby_ok,pdc_ok,power_downs,last_write,held_slot,scenario[2],frame_lines,pdaf_mode;
 int init_status,domain_owned,sen_users;
};
static struct i2c_client supply={.addr=0x28},sensor={.addr=0x10},module={.addr=0x51};
static int refs,wi,bad_mode,vendor;
static u8 bank[65536];
static struct i2c_client *find_client(struct cam *c, const char *k, int i){
 refs++;
 if(!strcmp(k,"xiaomi,regulators"))return &supply;
 assert(i==slot);
 return !strcmp(k,"xiaomi,sensors")?&sensor:&module;
}
static void put_device(struct device *dev){assert(refs>0);refs--;}
static bool sen_live(struct receiver *r){return r->domain_owned;}
static int i2c_transfer(int bus,struct i2c_msg *m,int n){
 assert(n==1 || n==2);
 assert(io.on && !pins[slot].value && pin.active==slot+1);
 assert(!m[0].flags && m[0].len==(n==1?3:2));
 if(fault())return -EREMOTEIO;
 int reg=m->buf[0]*256+m->buf[1];
 if(n==1){
  assert(m->addr==0x10 && reg!=0x100);
  const u32 *init=slot?init_ov16a1qofilm:init_ov64b40sunny;
  int limit=slot?ARRAY_SIZE(init_ov16a1qofilm):ARRAY_SIZE(init_ov64b40sunny);
  if(wi<limit)assert(init[wi]==((reg<<8)|m->buf[2]));
  else assert(!slot && reg==0x5f80+wi-limit && m->buf[2]==(wi-limit)%256);
  bank[reg]=m->buf[2];wi++;return 1;
 }
 assert(m[0].addr==m[1].addr && m[1].flags==I2C_M_RD);
 if(m->addr==0x51){
  assert(!slot && m[1].len<=4);
  if(reg==1){m[1].buf[0]=vendor;cal_offset=vendor==1?0x12d2:0x1e2c;}
  else {
   assert(reg==cal_offset);
   for(int i=0;i<m[1].len;i++)
    m[1].buf[i]=(cal_offset++-(vendor==1?0x12d2:0x1e2c))%256;
  }
 } else {
  assert(m->addr==0x10 && m[1].len==1);
  if(reg==0x300b||reg==0x300c)m[1].buf[0]=sensors[slot].id>>(reg==0x300b?8:0);
  else if(reg==0x0100)m[1].buf[0]=bad_mode;
  else m[1].buf[0]=bank[reg];
 }
 return n;
}
''' + receiver[receiver.index('static int ov_setting('):receiver.index('static int sen_clk(')] + r'''
static void one(int inject,int module_id,int mode){
 struct cam c={.io=&io,.pll=pll,.top=&top,.pins=&pin,.macro=&pins[4]};
 struct pinctrl_state idle={0},clock={slot+1};
 struct file owner={0},second={1};
 struct receiver r={.cam=&c,.sen_users=1,.domain_owned=1};
 c.mck[slot]=&clock;c.standby=&idle;
 for(int i=0;i<4;i++){c.reset[i]=&pins[i];pins[i].value=1;}
 c.sample[slot].id=sensors[slot].id;c.sample[slot].tests=1;
 pins[4].value=0;pll[0x308/4]=1;pll[0x30c/4]=96U<<14;
 memset(&top,0x88,sizeof(top)); memset(wl,8,sizeof(wl));wl[14]=0;
 struct regmap before=top;
 cutoff=inject;calls=wi=0;vendor=module_id;bad_mode=mode;
 int rc=ov_begin(&r,&owner,slot);
 if(inject||mode||!module_id)assert(rc<0&&!r.standby_ok);
 else{
  assert(!rc&&r.standby_ok==1&&r.pdc_ok==!slot&&c.occupied&&refs==3&&io.on);
  assert(wi==(slot?553:2525));
  assert(!ov_begin(&r,&owner,slot)&&ov_begin(&r,&second,slot)==-EBUSY);
  assert(!ov_end(&r)&&r.power_downs==1);
 }
 assert(!ov_end(&r)&&!r.owner&&!r.held&&!c.fault&&!c.occupied);
 assert(!refs&&!io.on&&!wl[14]&&!pin.active&&pins[slot].value);
 assert(!memcmp(&before,&top,sizeof(top)));
}
int main(void){
 (void)addresses;(void)match;(void)calibrating;
 int total=0;
 for(slot=0;slot<2;slot++){
  one(0,1,0);int steps=calls;
  one(0,1,1);total+=2;
  if(!slot){one(0,7,0);one(0,0,0);total+=2;}
  for(int i=1;i<=steps;i++)one(i,1,0);
  total+=steps;
 }
 printf("%d OV standby, power release and transfer failure cases passed\n",total);
}
'''
fixture['run'](code)

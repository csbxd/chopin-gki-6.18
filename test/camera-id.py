"""Build the real K10A camera power routine against artificial peripherals."""
from pathlib import Path
import subprocess
import tempfile

src=(Path(__file__).resolve().parents[1]/'chopin/chopin-camera.c').read_text()
code=r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define BIT(n) (1U<<(n))
#define GENMASK(h,l) ((UINT32_MAX>>(31-(h)))&(UINT32_MAX<<(l)))
#define FIELD_GET(m,v) (((v)&(m))>>__builtin_ctz(m))
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define __iomem
#define I2C_M_RD 1
struct mutex {int unused;};
struct device {void *driver;};
struct regulator {int on;};
struct gpio_desc {int value;};
struct pinctrl {int active;};
struct pinctrl_state {int id;};
struct regmap {u32 v[80];};
struct i2c_client {int addr;struct device dev;int adapter;};
struct i2c_msg {u16 addr;u8 *buf;u16 len;u16 flags;};
static int cutoff,calls,slot,match,calibrating,cal_offset;
static const u8 addresses[]={0x51,0x51,0x52,0x50};
static int fault(void){return ++calls==cutoff;}
static struct gpio_desc pins[5];
static struct regulator io;
static struct pinctrl pin;
static struct regmap top;
static u32 pll[256];
static u8 wl[16];
static void usleep_range(int lo,int hi){assert(lo>0&&lo<hi);}
static void udelay(int i){assert(i);}
static u32 readl(void *p){return *(u32*)p;}
static int regulator_enable(struct regulator *r){if(fault())return -EIO;assert(!r->on);r->on=1;return 0;}
static int regulator_disable(struct regulator *r){assert(r->on);r->on=0;return 0;}
static int regulator_is_enabled(struct regulator *r){return r->on;}
static int regulator_get_voltage(struct regulator *r){return 1800000;}
static int gpiod_direction_output(struct gpio_desc *p,int v){if(fault())return -EIO;p->value=v;return 0;}
static void gpiod_set_value_cansleep(struct gpio_desc *p,int v){p->value=v;}
static int pinctrl_select_state(struct pinctrl *p,struct pinctrl_state *s){
 if(s->id && fault())return -EIO;
 p->active=s->id;return 0;
}
static int regmap_read(struct regmap *m,u32 reg,u32 *v){
 assert(reg==96 || reg==112 || reg==256);*v=m->v[reg/4];return 0;
}
static int regmap_write(struct regmap *m,u32 reg,u32 v){
 if(reg==4 || reg==12)return 0;
 assert((reg&15)==4 || (reg&15)==8);
 if((reg&15)==4)m->v[(reg-4)/4]|=v;
 else m->v[(reg-8)/4]&=~v;
 return 0;
}
static int i2c_smbus_read_byte_data(struct i2c_client *c,int reg){
 assert(c->addr==40 && (reg==14 || (reg>=3 && reg<=6)));return wl[reg];
}
static int i2c_smbus_write_byte_data(struct i2c_client *c,int reg,int v){
 assert(c->addr==40 && (reg==14 || (reg>=3 && reg<=6)));
 if(slot>=2){
  assert(reg!=4 && reg!=6);
  if(reg==14)assert((v&~5)==2);
 }
 if((reg==14?(v&~wl[reg]):v!=8) && fault())return -EIO;
 wl[reg]=v;return 0;
}
static int i2c_transfer(int,struct i2c_msg*,int);
''' + src[src.index('#define CAM_IO_UV'):src.index('static struct i2c_client *find_client')] + \
src[src.index('static int check_wl'):src.index('static int identify_slot')] + r'''
static int i2c_transfer(int bus,struct i2c_msg *m,int n){
 const struct sensor *s=&sensors[slot];
 if(calibrating && m[0].addr==addresses[slot]){
  assert(match && io.on && !pins[slot].value && pin.active==slot+1);
  assert(n==2 && m[0].len==2 && !m[0].flags && m[1].flags==I2C_M_RD);
  assert(m[1].addr==m[0].addr && m[1].len>0 && m[1].len<=4);
  assert(cal_offset==m[0].buf[0]*256+m[0].buf[1]);
  if(fault())return -EREMOTEIO;
  for(int i=0;i<m[1].len;i++)m[1].buf[i]=(cal_offset++ & 255);
  return 2;
 }
 assert(n==2 && !m[0].flags && m[1].flags==I2C_M_RD && m[1].len==1);
 assert(m[0].addr==s->addr && m[1].addr==s->addr);
 assert(m->len==(slot==2?1:2));
 int reg=m->len==2?m->buf[0]*256+m->buf[1]:m->buf[0];
 assert(reg==s->id_reg || reg==s->id_reg+1);
 assert(io.on && !pins[slot].value && pin.active==slot+1);
 assert((wl[14]&BIT(s->avdd)) && wl[WL_SEL(s->avdd)]==128);
 if(slot==2)assert(pins[4].value);
 else assert((wl[14]&BIT(s->dvdd)) && wl[WL_SEL(s->dvdd)]==s->vsel);
 assert(((top.v[s->mux/4]>>s->shift)&CAMTG_MASK)==1);
 if(fault())return -EREMOTEIO;
 m[1].buf[0]=match?(reg==s->id_reg?s->id>>8:s->id&255):0;
 return 2;
}
static void one(int failure,int good) {
 const struct sensor *s=&sensors[slot];
 struct pinctrl_state idle={0},mck={slot+1};
 struct i2c_client rail={.addr=40},chip={.addr=s->addr};
 struct i2c_client cal={.addr=addresses[slot]};
 struct cam c={.io=&io,.pll=pll,.top=&top,.pins=&pin,.standby=&idle,.macro=&pins[4]};
 c.mck[slot]=&mck;
 assert(select_clock_pin(&c,slot)==&mck);
 if(slot<2){c.request8[slot]=true;c.mck8[slot]=&idle;assert(select_clock_pin(&c,slot)==&idle);}
 struct attempt a={.cam=&c,.sensor=s,.rail=&rail,.chip=&chip,.reset=&pins[slot],.mck=&mck};
 struct id_result r={0};u8 saved[16];
 u8 data[13]={};
 if(calibrating){
  a.cal=&cal; a.cal_offset=cal_offset=16373; a.cal_size=11; a.cal_data=data+1;
 }
 memset(wl,8,sizeof(wl));wl[14]=slot>=2?2:0;
 memset(&top,0x88,sizeof(top));
 memcpy(saved,wl,sizeof(wl));struct regmap original=top;
 for(int i=0;i<4;i++){c.reset[i]=&pins[i];pins[i].value=1;}
 pins[4].value=0;pll[0x308/4]=1;pll[0x30c/4]=96U<<14;
 calls=0;cutoff=failure;match=good;
 int result=sensor_cycle(&a,&r);
 assert(!c.fault && !r.cleanup && !a.touched && !io.on);
 assert(!memcmp(saved,wl,sizeof(wl)) && !memcmp(&original,&top,sizeof(top)));
 assert(!pin.active && !pins[4].value && pins[slot].value);
 if(failure || !match)assert(result<0);
 else assert(!result && r.id==s->id);
 if(calibrating){
  assert(!data[0]&&!data[12]);
  if(!match)assert(cal_offset==16373);
  if(!result){
   assert(cal_offset==16384);
   for(int i=0;i<11;i++)assert(data[i+1]==(16373+i)%256);
   a.cal_size=12; assert(read_calibration(&a)==-EINVAL);
   a.cal_size=11; cal.adapter=1; assert(read_calibration(&a)==-EINVAL);
  }
 }
}
int main(void) {
 int total=0;
 for(calibrating=0;calibrating<=1;calibrating++)
 for(slot=0;slot<4;slot++){
  one(0,1);int steps=calls;one(0,0);
  for(int n=1;n<=steps;n++)one(n,1);
  total+=steps+2;
 }
 printf("camera startup, ID, calibration, rollback and panel isolation: %d cases\n",total);
 return 0;
}
'''
def run(text):
    with tempfile.TemporaryDirectory() as tmp:
        path=Path(tmp)
        (path/'test.c').write_text(text)
        subprocess.run(['cc','-Wall','-Werror','-O2','-fsanitize=undefined',
                        '-fno-sanitize-recover=all',path/'test.c','-o',path/'test'],check=True)
        subprocess.run([path/'test'],check=True)


if __name__=='__main__':
    run(code)

"""Simulate DW9800VAF /dev/MAINAF init, bounds, smooth parking and power gating."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
src = (root / 'chopin/chopin-cam-af.h').read_text()
src = src[src.index('#define AF_MAGIC'):src.index('static const struct file_operations')]
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define __user
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define container_of(p,t,f) ((t *)(p))
#define guard(x) (void)
#define strscpy(d,s,n) snprintf((d),(n),"%s",(s))
#define usleep_range(a,b) assert((a)<(b))
#define I2C_M_RD 1
#define CAP_SYS_ADMIN 21
#define BIT(n) (1U<<(n))
#define WL_EN 0x0e
#define WL_SEL(i) (3+(i))
struct inode {int dummy;};
struct file {void *private_data;};
struct miscdevice {int id;};
struct device {void *driver;};
struct i2c_client {u16 addr; int adapter; struct device dev;};
struct i2c_msg {u16 addr, len, flags; u8 *buf;};
struct attempt {struct i2c_client *chip, *cal; u16 cal_offset, cal_size; u8 *cal_data;};
struct cam {int lock; bool fault, occupied;};
struct receiver {struct cam *cam; struct attempt *held; u32 held_slot; bool armed;};
static bool is_cam, is_admin;
static bool camera_uid(void){return is_cam;}
static bool capable(int c){(void)c;return is_admin;}
static int copy_from_user(void *d,const void *s,size_t n){if(!s)return 1;memcpy(d,s,n);return 0;}
static int copy_to_user(void *d,const void *s,size_t n){if(!d)return 1;memcpy(d,s,n);return 0;}
static u8 vcm_regs[32], wl2_regs[16]={[0x0e]=0x02,[0x06]=0x40}, eeprom_vendor=1;
static int i2c_writes, i2c_reads, pos_writes;
static u16 last_pos_written;
static struct i2c_client af_client={.addr=0x0c,.adapter=2};
static struct i2c_client wl2_client={.addr=0x28,.adapter=9};
static struct i2c_client *find_client(struct cam *c,const char *p,int i){
 if(!strcmp(p,"xiaomi,regulators")&&i==1)return &wl2_client;
 assert(!strcmp(p,"xiaomi,main-af")&&i==0);return &af_client;
}
static void put_device(struct device *d){assert(d==&af_client.dev||d==&wl2_client.dev);}
static int i2c_smbus_read_byte_data(struct i2c_client *cl,u8 reg){
 assert(cl==&wl2_client&&reg<16);return wl2_regs[reg];
}
static int i2c_smbus_write_byte_data(struct i2c_client *cl,u8 reg,u8 val){
 assert(cl==&wl2_client&&reg!=WL_SEL(1));
 if(reg==WL_EN)assert((val&BIT(1))==(wl2_regs[WL_EN]&BIT(1)));
 wl2_regs[reg]=val;return 0;
}
static int read_calibration(struct attempt *a){
 assert(a->cal_offset==1&&a->cal_size==1);*a->cal_data=eeprom_vendor;return 0;
}
static int i2c_transfer(int bus,struct i2c_msg *m,int n){
 assert(bus==2&&m[0].addr==0x0c);
 if(n==1&&m[0].len==2){
  u8 r=m[0].buf[0];
  assert(r==0x02||r==0x06||r==0x07||r==0x10);
  vcm_regs[r]=m[0].buf[1];i2c_writes++;return 1;
 }
 if(n==1&&m[0].len==3){
  assert(m[0].buf[0]==0x03&&m[0].buf[1]<=3);
  vcm_regs[3]=m[0].buf[1];vcm_regs[4]=m[0].buf[2];
  last_pos_written=((u16)m[0].buf[1]<<8)|m[0].buf[2];
  pos_writes++;i2c_writes++;return 1;
 }
 if(n==2&&m[0].len==1&&m[1].len==1&&(m[1].flags&I2C_M_RD)){
  u8 r=m[0].buf[0];
  m[1].buf[0]=vcm_regs[r];i2c_reads++;return 2;
 }
 assert(0);return -EIO;
}
''' + src + r'''
int main(void){
 _Static_assert(sizeof(struct af_motor_info)==16,"motor info ABI");
 _Static_assert(sizeof(struct af_motor_name)==32,"motor name ABI");
 struct cam c={.occupied=false};
 struct i2c_client chip={.addr=0x10}, cal={.addr=0x51};
 struct attempt a={.chip=&chip,.cal=&cal};
 struct receiver r={.cam=&c,.held=&a,.held_slot=0,.armed=false};
 struct main_af af={.r=&r,.macro_pos=AF_MAX_POS};
 struct file f={.private_data=&af.misc};

 assert(af_open(NULL,&f)==-EACCES);
 is_cam=true;
 assert(af_open(NULL,&f)==-EHOSTDOWN);
 r.armed=true;
 assert(!af_open(NULL,&f)&&af.users==1);

 struct af_motor_name nm={};
 strcpy((char*)nm.name,"OTHER");
 assert(af_ioctl(&f,AFIOC_S_SETDRVNAME,(uintptr_t)&nm)==-ENODEV);
 assert(af_ioctl(&f,AFIOC_G_GETDRVNAME,(uintptr_t)&nm)==0);
 strcpy((char*)nm.name,"DW9800VAF");
 assert(af_ioctl(&f,AFIOC_S_SETDRVNAME,(uintptr_t)&nm)==1&&af.selected);
 assert(af_ioctl(&f,AFIOC_G_GETDRVNAME,(uintptr_t)&nm)==1&&!strcmp((char*)nm.name,"dw9800vaf"));

 /* Moving while main sensor is unpowered must fail closed. */
 assert(af_ioctl(&f,AFIOC_T_MOVETO,400)==-EHOSTDOWN&&!i2c_writes);
 assert(af_ioctl(&f,AFIOC_T_MOVETO,1024)==-EINVAL);

 /* Power main sensor and move to 900 (Sunny vendor=1). */
 c.occupied=true;
 assert(!af_ioctl(&f,AFIOC_T_MOVETO,900)&&af.hw_init&&af.rail_on&&wl2_regs[WL_EN]==0x0a&&wl2_regs[WL_SEL(3)]==128&&af.curr_pos==900&&vcm_regs[7]==0x66&&last_pos_written==900);
 struct af_motor_info info={};
 assert(!af_ioctl(&f,AFIOC_G_MOTORINFO,(uintptr_t)&info)&&info.current_pos==900&&info.macro_pos==1023&&info.is_open);

 /* Release smoothly parks from 900 -> 800 -> ... -> 512, sleeps and drops WL2 LDO3 while keeping LDO1 display bit. */
 int before_park=pos_writes;
 assert(!af_release(NULL,&f)&&!af.users&&!af.hw_init&&!af.rail_on&&wl2_regs[WL_EN]==0x02&&wl2_regs[WL_SEL(3)]==0x40&&af.parks==1);
 assert(pos_writes>before_park+4&&last_pos_written==512&&vcm_regs[2]==0x01);

 /* Ofilm vendor=7 uses reg 0x07=0x6f and 0x10=0x01. */
 eeprom_vendor=7;
 f.private_data=&af.misc;
 assert(!af_open(NULL,&f));
 assert(!af_ioctl(&f,AFIOC_T_MOVETO,200)&&vcm_regs[7]==0x6f&&vcm_regs[0x10]==0x01&&af.curr_pos==200);
 assert(!af_release(NULL,&f)&&last_pos_written==512&&vcm_regs[2]==0x01&&af.parks==2);
 puts("DW9800VAF /dev/MAINAF ABI, Sunny/Ofilm init, bounds, power gating and smooth park passed");
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

"""Native 64-bit tests for the board sensor discovery ioctls. No device required."""
from pathlib import Path
import subprocess
import tempfile

folder = Path(__file__).resolve().parents[1] / "chopin"
header = (folder / "chopin-receiver.h").read_text()
setup = r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <assert.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#include "chopin-sensor-info.h"
#define BIT(n) (1U<<(n))
#define U32_MAX UINT32_MAX
#define ARRAY_SIZE(a) (sizeof(a)/sizeof(*(a)))
#define __user
#define __iomem
#define guard(name) (void)
#define u64_to_user_ptr(x) ((void *)(uintptr_t)(x))
#define get_user(v,p) ((p)?((v)=*(p),0):-EFAULT)
#define put_user(v,p) ({ __typeof__(p) _p=(p); _p?(*_p=(v),0):-EFAULT; })
#define strscpy(d,s,n) snprintf((char *)(d),n,"%s",s)
struct file {void *private_data;};
struct miscdevice {int dummy;};
struct id_result {u32 tests, result, cleanup, id;};
struct cam {struct id_result sample[4]; u32 top; int lock; bool request8[2];};
struct sensor {u32 id;};
static const struct sensor sensors[]={{0x6442},{0x1641},{0x02e0},{0x0355}};
static bool permitted=true;
static u32 khz=2496000;
static int camera_uid(void){return permitted;}
static int regmap_read(u32 top,int reg,u32 *val){assert(reg==0x30);*val=top;return 0;}
static u32 mclk_parent_khz(struct cam *c){return khz;}
static int copy_to_user(void *d,const void *s,size_t n){
  if(!d||!s)return 1;
  memcpy(d,s,n);return 0;
}
#define copy_from_user copy_to_user
static int identify_slot(struct cam *cam, int i){
  assert((unsigned)i<4);
  cam->sample[i]=(struct id_result){.id=sensors[i].id,.tests=1};return 0;
}
'''
code = header[header.index("struct sensor_range {"):header.index("struct cam_bus_gate {")]
code += r'''
static bool sen_live(struct receiver *r){return r->domain_owned;}
static int ov_begin(struct receiver *r, struct file *f, u32 s){return -EHOSTDOWN;}
static int ov_end(struct receiver *r){return 0;}
static int sen_clk(struct receiver *r, int i, bool on){return 0;}
'''
code += header[header.index("static int isp_rate("):header.index("/* Mappings are intentionally")]
tests = r'''
int main(void) {
  _Static_assert(sizeof(struct camera_info)==48 && sizeof(struct camera_metadata)==24 &&
                 sizeof(struct camera_feature)==24 && sizeof(struct isp_rates)==44,"ABI");
  struct cam c={.top=3<<16};
  struct receiver r={.cam=&c,.visible=3};
  struct file f={.private_data=&r};
  struct isp_rates rates={};
  u32 mhz=0;
  assert(sen_ioctl(&f,SEN_ISP_RATES,(uintptr_t)&rates)==-EIO);
  r.domain_owned=1;
  assert(!sen_ioctl(&f,SEN_ISP_RATES,(uintptr_t)&rates));
  assert(rates.count==1 && rates.mhz[0]==624 && rates.mhz[1]==0);
  assert(!sen_ioctl(&f,SEN_CURRENT_ISP,(uintptr_t)&mhz) && mhz==624);
  c.top=2<<16;
  assert(sen_ioctl(&f,SEN_ISP_RATES,(uintptr_t)&rates)==-ERANGE);
  c.top=3<<16;khz=0;
  assert(sen_ioctl(&f,SEN_ISP_RATES,(uintptr_t)&rates)==-ERANGE);
  struct camera_info info;
  u32 bytes=sizeof(info);
  struct camera_feature q={.number=KD_SELECT,.result=(uintptr_t)&info,.size=(uintptr_t)&bytes};
  u8 data[445];
  struct camera_metadata req={.info=(uintptr_t)data,.resolution=(uintptr_t)(data+296)};
  permitted=false;
  assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&q)==-EACCES);
  permitted=true;
  assert(kd_ioctl(&f,KD_GET_INFO,(uintptr_t)&req)==-ENODEV);
  --bytes;assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&q)==-EMSGSIZE);
  assert(!c.sample[0].tests);
  bytes++;
  for (int i=0;i<4;i++) {
    q.slot=req.slot=i;
    int rc=kd_ioctl(&f,KD_FEATURE,(uintptr_t)&q);
    if(i>1){
      assert(rc==-ENODEV && !c.sample[i].tests);
      r.visible=BIT(i);
      assert(!kd_ioctl(&f,KD_FEATURE,(uintptr_t)&q));
    } else assert(!rc);
    assert(bytes==sizeof(info)&&info.id==sensors[i].id);
    assert(!strcmp((char *)info.name,sensor_names[i])&&!info.reserved&&!info.pad);
    memset(data,0xcd,sizeof(data));
    assert(!kd_ioctl(&f,KD_GET_INFO,(uintptr_t)&req));
    assert(!memcmp(data,sensor_metadata[i],444)&&data[444]==0xcd);
    c.sample[i].cleanup=1;
    assert(kd_ioctl(&f,KD_GET_INFO,(uintptr_t)&req)==-ENODEV);
    c.sample[i].cleanup=0;
    r.visible=3;
    if(i>1)assert(kd_ioctl(&f,KD_GET_INFO,(uintptr_t)&req)==-ENODEV);
  }
  assert(r.metadata==4 && r.selections==4);
  u64 pair[2]={};
  u16 dst[62];
  struct camera_feature query={.result=(uintptr_t)&pair,.size=(uintptr_t)&bytes};
  const u32 features[]={KD_FPS,KD_MIPI_RATE,KD_PIXEL_CLOCK,KD_PERIOD,KD_CROP,KD_VC,KD_VC2};
  bytes=sizeof(pair);
  for (u32 i=0;i<4;i++) {
    r.visible=1<<i;
    query.slot=i;
    for (u32 j=0;j<20;j++) {
      const struct sensor_scenario *v=&sensor_modes[i][j];
      const u32 scalars[]={v->fps10,v->mipi,v->pclk,v->period};
      for (int k=0;k<7;k++) {
        query.number=features[k];
        memset(dst,0xcd,sizeof(dst)); pair[0]=j;pair[1]=(uintptr_t)dst;
        assert(!kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query) && pair[0]==j);
        if(k<4)assert(pair[1]==scalars[k] && dst[0]==0xcdcd);
        if(k==4)assert(!memcmp(dst,v->crop,32) && dst[16]==0xcdcd);
        if(k==5)assert(!memcmp(dst,sensor_vc[i][j],60) && dst[30]==0xcdcd);
        if(k==6)assert(!dst[60] && dst[61]==0xcdcd);
      }
    }
  }
  assert(r.scalars==320 && r.crops==80 && r.vc2_absent==80 && !r.failed_queries);
  pair[0]=20;assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query)==-EINVAL);
  pair[0]=0;bytes=15;assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query)==-EMSGSIZE);
  bytes=16;pair[1]=0;assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query)==-EFAULT);
  query.number=KD_DRIVE;bytes=4;pair[0]=1;
  assert(!kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query));
  pair[0]=2;assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query)==-ERANGE);
  r.visible=3;
  query.slot=0;pair[0]=3;
  assert(!kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query)&&c.request8[0]&&!c.request8[1]);
  pair[0]=1;assert(!kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query)&&!c.request8[0]);
  q.slot=UINT32_MAX;
  assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&q)==-ENODEV);
  q.slot=0;
  for (int i=0; i<2; i++) {
    q.number=i?UINT32_MAX:0;
    assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&q)==-EOPNOTSUPP);
  }
  assert(r.unknown_cmd==2);
  puts("sensor ABI, masks, physical ID checks, CAM clock and 560 scenario queries passed");
}
'''
with tempfile.TemporaryDirectory() as temp:
    exe = Path(temp) / 'camera-abi'
    subprocess.run(['cc','-std=gnu11','-O2','-Wall','-Werror','-I',folder,
                    '-o',exe,'-xc','-'],input=setup+code+tests,text=True,check=True)
    subprocess.run([exe],check=True)

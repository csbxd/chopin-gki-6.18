"""Native 64-bit tests for the board sensor discovery ioctls. No device required."""
from pathlib import Path
import subprocess
import runpy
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
#define BUILD_BUG_ON(x) _Static_assert(!(x), #x)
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
struct cam {struct id_result sample[4]; u32 top; int lock; bool request8[2],fault;};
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
static bool ov_stream_allowed(const struct receiver *r){return r->chart || r->live;}
static int ov_begin(struct receiver *r, struct file *f, u32 s){return -EHOSTDOWN;}
static int ov_end(struct receiver *r){return 0;}
static int ov_control(struct receiver *r,struct file *f,void *d){return -ENODEV;}
static int ov_set_control(struct receiver *r,struct file *f,const struct camera_feature *q){return -ENODEV;}
static int ov_change_stream(struct receiver *r,struct file *f,u32 i,bool on){return -ENODEV;}
static int sen_clk(struct receiver *r, int i, bool on){return 0;}
'''
code += header[header.index("static int isp_level_mhz("):header.index("/* Mappings are intentionally")]
isp=(folder/"chopin-cam-isp.h").read_text()
code+=runpy.run_path(str(Path(__file__).with_name('camera-event.py')))['fixture']
code += r'''
#include <stddef.h>
#define BIT_ULL(n) (1ULL<<(n))
#define container_of(p,t,m) ((t *)((char *)(p)-offsetof(t,m)))
#define PAGE_SHIFT 12
#define VM_EXEC 4
#define VM_SHARED 8
#define VM_MAYEXEC 16
#define VM_IO 32
#define VM_DONTEXPAND 64
#define VM_DONTDUMP 128
#define VM_DONTCOPY 256
#define vm_flags_clear(v,m) ((v)->vm_flags&=~(m))
#define vm_flags_set(v,m) ((v)->vm_flags|=(m))
#define pgprot_device(p) 777
#define K10A_CAMSV_GATES 0x1e00
#define K10A_ISP_MASK 0x7ff
#define RAW_MAIN_GATE (BIT(6)|BIT(7))
struct inode;
struct cam_mdp {bool test_ok,pm_on;};
struct cam_raw {bool routes_ok;u32 endpoints;int error;};
struct vm_area_struct {unsigned long vm_flags,vm_pgoff,vm_start,vm_end,vm_page_prot;};
#define NSEC_PER_SEC 1000000000ULL
#define mult_frac(x,n,d) (((x)/(d))*(n)+(((x)%(d))*(n))/(d))
static u64 ktime_get_mono_fast_ns(void){return 5000000000ULL;}
static u64 ktime_get_boot_fast_ns(void){return 6000000000ULL;}
#define K10A_ISP_LINES 11
struct isp_source {struct isp_event_queue queue;bool sv;void *base;u32 completed;};
struct isp_interrupts {bool access;u32 active,maps,wake,reset,vf_stop;
 unsigned keys;char names[32][32];struct isp_source source[11];};
static void writel(u32 v,void *p){*(u32*)p=v;}
static void isp_wake_end(struct isp_interrupts *i){i->wake=0;}
static int isp_wake_change(struct isp_interrupts *i,u32 value){i->wake=value;return 0;}
static int isp_idle_reset(struct isp_interrupts *i,u32 n){assert(n<11);i->reset=BIT(n);return 0;}
static int isp_vf_drain(struct isp_interrupts *i,u32 n){assert(n<3);i->vf_stop|=BIT(n);return 0;}
static int remap_error;
static int io_remap_pfn_range(struct vm_area_struct *v,unsigned long base,unsigned long pfn,
                              unsigned long size,unsigned long prot){
  assert(pfn==v->vm_pgoff && base==v->vm_start && size==v->vm_end-v->vm_start);
  assert(prot==777 && !(v->vm_flags&(VM_EXEC|VM_MAYEXEC)));
  unsigned long required=VM_IO|VM_DONTEXPAND|VM_DONTDUMP|VM_DONTCOPY;
  assert((v->vm_flags&required)==required);
  return remap_error;
}
static int raw_display_check(struct cam_raw *s,bool active){assert(active);return s->error;}
static u32 readl(void *reg){return *(u32 *)reg;}
'''
code += r'''
#define SZ_64M (64U<<20)
#define lower_32_bits(v) ((u32)(v))
#define IS_ERR(x) (!(x))
#define PTR_ERR(x) (-EBADF)
typedef int32_t s32;
struct dma_buf {int refs;u32 size;const char *exp_name;};
struct cam_iova_item {struct dma_buf *buf;struct{u64 start;}map;u32 region;};
struct cam_heap {int map_lock;u32 map_count;struct cam_iova_item map_list[1];};
static struct dma_buf a_buf={1,4096,"system"}, b_buf={1,4096,"system-uncached"};
static struct dma_buf *test_buffer=&a_buf;
static struct dma_buf *dma_buf_get(int fd){if(fd!=7)return NULL;test_buffer->refs++;return test_buffer;}
static void dma_buf_put(struct dma_buf *buf){assert(buf->refs>1);buf->refs--;}
'''
queue=(folder/"chopin-cam-queue.h").read_text()
code+=queue[queue.index('struct cq_buffer_ctrl {'):queue.index('static int isp_buffer_stats(')]
code += isp[isp.index('struct isp_level {'):isp.index('static const struct file_operations isp_ops')]
tests = r'''
static void check_isp(void){
  _Static_assert(K10A_ISP_RATES==0xc02c6b15 && K10A_ISP_CURRENT==0xc0086b16 &&
                 K10A_SV_RATES==0xc02c6b29 && K10A_SV_CURRENT==0xc0086b28, "ISP6s ABI");
  u32 gate=0;
  struct cam c={.top=3<<16};
  struct cam_raw s={.routes_ok=true,.endpoints=15};
  struct cam_mdp m={true,true};
  struct isp_interrupts hw={.access=1,.active=K10A_ISP_MASK,.keys=1};
  struct receiver r={.cam=&c,.domain_owned=1,.raw=&s,.mdp=&m,.cg=&gate,.irq=&hw};
  struct file f={.private_data=&r.isp};
  struct isp_rates rates;
  struct isp_level level;
  assert(isp_open(NULL,&f)==-EHOSTDOWN);
  r.armed=r.isp_enabled=true;
  hw.active=0x7fe;assert(isp_open(NULL,&f)==-EHOSTDOWN);hw.active=0x7ff;
  permitted=false;assert(isp_open(NULL,&f)==-EACCES);permitted=true;
  assert(!isp_open(NULL,&f)&&r.isp_users==1);
  assert(!isp_ioctl(&f,K10A_ISP_RATES,(uintptr_t)&rates)&&rates.count==1&&rates.mhz[0]==624);
  assert(!isp_ioctl(&f,K10A_SV_RATES,(uintptr_t)&rates)&&!rates.mhz[9]);
  assert(!isp_ioctl(&f,K10A_ISP_CURRENT,(uintptr_t)&level)&&level.current_mhz==624);
  assert(!isp_ioctl(&f,K10A_SV_CURRENT,(uintptr_t)&level)&&level.target_mhz==624);
  assert(isp_ioctl(&f,K10A_ISP_CURRENT,0)==-EFAULT);
  assert(isp_ioctl(&f,SEN_ISP_RATES,0)==-ENOTTY);
  assert(isp_ioctl(&f,_IO('k',21),0)==-ENOTTY);
  assert(r.isp_clocks==4&&r.isp_unknown==1);
  u32 vote=624;
  assert(!isp_ioctl(&f,_IOWR('k',20,u32),(uintptr_t)&vote)&&r.isp_rate_mhz==624);
  vote=312;assert(isp_ioctl(&f,K10A_ISP_UPDATE,(uintptr_t)&vote)==-ERANGE);
  khz=0;vote=624;assert(isp_ioctl(&f,K10A_ISP_UPDATE,(uintptr_t)&vote)==-ERANGE);
  khz=2496000;assert(isp_ioctl(&f,K10A_ISP_UPDATE,0)==-EFAULT&&r.isp_votes==1);
  _Static_assert(sizeof(struct cq_buffer_ctrl)==40 && sizeof(struct cq_buffer_id)==104 &&
                 sizeof(struct cq_note)==44,"ISP buffer ABI");
  struct isp_buffers b={};
  u32 frame[8192]={}, pair[2]={1,7};
  hw.source[0].base=frame;hw.source[3].base=frame;hw.source[3].sv=true;
  frame[0x1f04/4]=0x400;
  assert(isp_ioctl(&f,K10A_ISP_VF,(uintptr_t)pair)==-EACCES);
  r.chart=true;
  assert(!isp_ioctl(&f,K10A_ISP_VF,(uintptr_t)pair)&&frame[0x1f04/4]==0x401);
  pair[0]=0;assert(!isp_ioctl(&f,K10A_ISP_VF,(uintptr_t)pair)&&frame[0x1f04/4]==0x400);
  assert(hw.vf_stop==1);
  pair[1]=10;assert(isp_ioctl(&f,K10A_ISP_VF,(uintptr_t)pair)==-EINVAL);
  pair[0]=11;assert(!isp_ioctl(&f,K10A_ISP_VF,(uintptr_t)pair)&&frame[0x134/4]==1);
  pair[0]=10;assert(!isp_ioctl(&f,K10A_ISP_VF,(uintptr_t)pair)&&!frame[0x134/4]);
  struct cam_heap h={.map_count=1};
  h.map_list[0].buf=&a_buf;h.map_list[0].map.start=0x290000000ULL;
  r.buffers=&b;r.heap=&h;
  struct cq_note cq={.path={{7,0x90000000,0x90000004}},.exposures=1};
  assert(!isp_ioctl(&f,K10A_ISP_NOTE,(uintptr_t)&cq)&&b.notes==1);
  cq.path[0][1]+=4096;
  assert(isp_ioctl(&f,K10A_ISP_NOTE,(uintptr_t)&cq)==-ERANGE && b.notes==1);
  u8 dma_active[32]={[0]=1,[4]=1};
  struct cq_buffer_ctrl bc={.enables=(uintptr_t)dma_active};
  assert(!isp_ioctl(&f,K10A_ISP_BUFFER,(uintptr_t)&bc)&&b.active[0]==17);
  bc.action=1;assert(!isp_ioctl(&f,K10A_ISP_BUFFER,(uintptr_t)&bc)&&b.active[0]==16);
  bc.stream=32;assert(isp_ioctl(&f,K10A_ISP_BUFFER,(uintptr_t)&bc)==-EINVAL);
  struct cq_buffer_id id={.node=7,.channel=13,.fd=7};
  assert(!isp_ioctl(&f,K10A_ISP_IMPORT,(uintptr_t)&id)&&a_buf.refs==2);
  assert(!isp_ioctl(&f,K10A_ISP_IMPORT,(uintptr_t)&id)&&a_buf.refs==2);
  assert(!isp_ioctl(&f,K10A_ISP_FREE,(uintptr_t)&id)&&a_buf.refs==2);
  test_buffer=&b_buf;
  assert(!isp_ioctl(&f,K10A_ISP_IMPORT,(uintptr_t)&id)&&b_buf.refs==2);
  assert(b.replacements==1 && b.held==2 && a_buf.refs==2);
  assert(!isp_ioctl(&f,K10A_ISP_FREE,(uintptr_t)&id)&&b_buf.refs==1&&a_buf.refs==2);
  assert(isp_ioctl(&f,K10A_ISP_FREE,(uintptr_t)&id)==-ENOENT);
  assert(!isp_ioctl(&f,K10A_ISP_FREE_NODE,(uintptr_t)&id)&&a_buf.refs==1);
  assert(!isp_ioctl(&f,K10A_ISP_IMPORT,(uintptr_t)&id)&&b_buf.refs==2);
  isp_unpin(&b,-1);
  assert(!b.held&&b_buf.refs==1&&b.imports==b.releases&&b.imports==4);
  struct cam_event_key key={.name="camera-test"};
  assert(!isp_ioctl(&f,ISP6S_NAME,(uintptr_t)&key)&&key.id==1);
  assert(!isp_ioctl(&f,ISP6S_NAME,(uintptr_t)&key)&&key.id==1&&hw.keys==2);
  struct isp_event_queue *q=&hw.source[0].queue;
  isp_event_init(q);
  struct cam_event_wait ev={.key=1,.mask=BIT(6),.timeout_ms=10};
  assert(isp_ioctl(&f,ISP6S_WAIT,(uintptr_t)&ev)==-EFAULT);
  assert(!isp_ioctl(&f,ISP6S_FLUSH,(uintptr_t)&ev));
  assert(!isp_ioctl(&f,ISP6S_WAIT,(uintptr_t)&ev)&&!q->sof&&q->flushes==1);
  isp_event_post(q,BIT(0)|BIT(6),0,false);
  assert(!isp_ioctl(&f,ISP6S_WAIT,(uintptr_t)&ev)&&q->sof==1);
  u32 idx=0;
  assert(!isp_ioctl(&f,ISP6S_SOF,(uintptr_t)&idx)&&idx==1);
  idx=0;assert(!isp_ioctl(&f,ISP6S_VSYNC,(uintptr_t)&idx)&&idx==1);
  assert(!isp_ioctl(&f,ISP6S_VRESET,0)&&!q->vsync);
  ev.key=2;assert(isp_ioctl(&f,ISP6S_WAIT,(uintptr_t)&ev)==-EINVAL);
  gate=BIT(7);assert(isp_ioctl(&f,K10A_ISP_CURRENT,0)==-EHOSTDOWN);gate=0;
  s.error=-EIO;assert(!isp_ready(&r));s.error=0;
  s.endpoints=7;assert(!isp_ready(&r));s.endpoints=15;
  u32 word=1;
  assert(!isp_ioctl(&f,K10A_ISP_WAKE,(uintptr_t)&word)&&hw.wake==1);
  assert(isp_ioctl(&f,K10A_ISP_RESET,(uintptr_t)&word)==-EINVAL);
  assert(r.reset_calls==1&&r.reset_failed==1&&r.reset_errno==-EINVAL);
  for(word=7;word<=17;word++)
    assert(!isp_ioctl(&f,K10A_ISP_RESET,(uintptr_t)&word)&&hw.reset==BIT(word-7));
  assert(isp_ioctl(&f,K10A_ISP_RESET,(uintptr_t)&word)==-EINVAL);
  struct vm_area_struct a={.vm_flags=VM_SHARED|VM_MAYEXEC};
  for(int j=4;j<=17;j++){
    a.vm_end=j<10?0x8000:0x1000;
    a.vm_pgoff=(j<10 ? 0x1a030+((j-4)%3)*0x20+(j<7?8:0) : 0x1a090+j-10);
    assert(isp_region(a.vm_pgoff,a.vm_end)==j);
    assert(isp_region(a.vm_pgoff,a.vm_end+1)==-EINVAL);
    assert(!isp_mmap(&f,&a));
  }
  assert(r.isp_windows==0x3fff0 && r.isp_map_calls==14 && hw.maps==14);
  remap_error=-EIO;assert(isp_mmap(&f,&a)==-EIO && hw.maps==14);
  gate=K10A_CAMSV_GATES;assert(isp_mmap(&f,&a)==-EHOSTDOWN);gate=0;
  a.vm_pgoff=0x10000001a090UL;assert(isp_mmap(&f,&a)==-EINVAL);
  a.vm_pgoff=0x1a001;assert(isp_mmap(&f,&a)==-EINVAL);
  a.vm_flags|=VM_EXEC;assert(isp_mmap(&f,&a)==-EACCES);
  assert(!isp_close(NULL,&f)&&!r.isp_users&&!hw.wake);
}
int main(void) {
  check_isp();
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
  pair[0]=4;assert(!kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query));
  pair[0]=5;assert(kd_ioctl(&f,KD_FEATURE,(uintptr_t)&query)==-ERANGE);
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

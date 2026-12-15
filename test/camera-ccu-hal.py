"""Exercise native HAL address ownership and controller message bounds without a device."""
from pathlib import Path
import runpy

here=Path(__file__).resolve()
folder=here.parents[1]/'chopin'
run=runpy.run_path(str(here.with_name('camera-domain.py')))['run']
api=(folder/'chopin-ccu-hal.h').read_text()
boot=(folder/'chopin-ccu-boot.h').read_text()
pre=r'''
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <sys/ioctl.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
#define ARRAY_SIZE(a) (sizeof(a)/sizeof(*(a)))
#define IS_ALIGNED(v,n) (!((v)&((n)-1)))
#define SZ_1M (1U<<20)
#define SZ_2M (2U<<20)
#define SZ_4M (4U<<20)
#define SZ_8M (8U<<20)
#define U32_MAX UINT32_MAX
#define __user
#define __iomem
#define guard(x) (void)
#define IS_ERR(x) (!(x))
#define PTR_ERR(x) (-EBADF)
#define lower_32_bits(v) ((u32)(v))
#define u64_to_user_ptr(v) ((void*)(uintptr_t)(v))
#define kzalloc(n,f) calloc(1,n)
#define kfree_sensitive(x) free(x)
#define wmb() ((void)0)
static int copy_from_user(void *to, const void *from, size_t bytes){
 if(!to||!from)return 1;
 memcpy(to,from,bytes);return 0;
}
#define copy_to_user copy_from_user
struct miscdevice {int dummy;};
struct dma_buf {int refs;u32 size;};
struct cam_iova_item {struct dma_buf *buf;u32 region;struct {u64 start;}map;};
struct cam_heap {struct cam_iova_item map_list[4];int map_count,map_lock;};
struct ccu_service {bool live,ipc,complete;};
struct control_core {void *data,*regs;struct ccu_service *service;};
struct cam_control {struct control_core *core;bool verified;u32 refs;};
struct camera {bool fault;};
struct receiver {struct cam_heap *heap;struct cam_control *ccu;struct camera *cam;bool armed;};
static struct dma_buf buffers[3]={{.size=SZ_8M},{.size=SZ_4M},{.size=SZ_1M}};
static struct dma_buf *dma_buf_get(u32 fd){
 if(fd>2)return NULL;
 buffers[fd].refs++;return buffers+fd;
}
static void dma_buf_put(struct dma_buf *b){assert(b->refs>0);--b->refs;}
static u32 ram[32768],regs[1024];
static int commands,timeout;
static u32 readl(void *p){return *(u32*)p;}
'''
pre+=boot[boot.index('#define CCU_RX_RING'):boot.index('struct control_notice {')]
pre+=r'''
static void writel(u32 value,void *p){
 *(u32*)p=value;
 if(p==regs+0x3c/4){
  commands++;
  u32 *q=ram+CCU_IPC_BUFFER/4;
  assert(q[0]==q[1]+1&&q[2]==1&&q[3]==4);
  assert(q[4]==0x80003e00&&q[5]==0x80005200&&q[8]==0x66669999);
  if(timeout)return;
  ram[CCU_OUT_BEGIN/4]=ram[CCU_IN_BEGIN/4]+1;
  q[1]++;q[8]=0;
 }
}
#define readl_poll_timeout(p,v,test,gap,limit) ({v=readl(p);(test)?0:-ETIMEDOUT;})
'''
logic=api[api.index('#define KCC_POWER'):api.index('static int control_shutdown(')]
logic+=api[api.index('static int control_send('):api.index('static int control_wait(')]
tests=r'''
int main(void){
 _Static_assert(sizeof(struct control_power)==120&&sizeof(struct control_alloc)==40&&
                 sizeof(struct control_ipc)==48&&sizeof(struct ccu_run_buffer)==24,"native ABI");
 struct ccu_service service={true,true,true};
 struct control_core core={.data=ram,.regs=regs,.service=&service};
 struct cam_control c={.core=&core,.verified=true,.refs=3};
 struct camera camera={};
 struct cam_heap heap={.map_count=3};
 struct receiver r={&heap,&c,&camera,true};
 struct control_provider v={.r=&r,.active=true};
 assert(control_live(&v));camera.fault=true;assert(!control_live(&v));camera.fault=false;
 for(int i=0;i<3;i++){
  heap.map_list[i].buf=buffers+i;
  heap.map_list[i].region=i==2?0:7;
  heap.map_list[i].map.start=i==1?0x247400000ULL:0x247800000ULL;
 }
 struct control_files ids={{1,2,U32_MAX}};
 assert(control_import(&v,&ids)==-EXDEV&&!buffers[1].refs&&!buffers[2].refs);
 ids.ids[1]=0;assert(!control_import(&v,&ids)&&v.imports==2);
 assert(!control_import(&v,&ids)&&buffers[0].refs==1&&buffers[1].refs==1);
 struct ccu_run_buffer a={.ctrl=v.ctrl_low,.ref=v.ref_low,.ref_mb=4,.backup=v.ctrl_low+SZ_2M};
 v.log[0]=v.ctrl_low;v.log[1]=v.ctrl_low+SZ_1M;
 assert(control_bounds(&v,&a));a.ref++;assert(!control_bounds(&v,&a));
 a.ref=v.ref_low+SZ_8M;assert(!control_bounds(&v,&a));
 a.ref=v.ref_low;a.backup++;assert(!control_bounds(&v,&a));
 control_release_files(&v);assert(!buffers[0].refs&&!buffers[1].refs);
 u32 in=42,out=0;
 struct control_ipc q={.feature=1,.slot=0,.command=4,.input=(uintptr_t)&in,.in_bytes=4,
                        .output=(uintptr_t)&out,.out_bytes=4};
 assert(control_send(&v,&q)==-EHOSTDOWN);v.running=true;
 assert(control_send(&v,&q)==-EPROTO);
 ram[0]=0x80003e00;ram[1]=0x80005200;ram[2]=0x3e00;ram[3]=0x5200;ram[4]=0xce88;
 q.in_bytes=5121;assert(control_send(&v,&q)==-EINVAL);q.in_bytes=4;
 q.out_bytes=2049;assert(control_send(&v,&q)==-EINVAL);q.out_bytes=4;
 assert(!commands&&!control_send(&v,&q)&&out==43&&commands==1);
 timeout=1;assert(control_send(&v,&q)==-ETIMEDOUT&&commands==2);
 assert(control_send(&v,&q)==-EBUSY&&commands==2);
 puts("CCU buffer refcounts, shared region bounds and request/acknowledge lifecycle passed");
}
'''
run(pre+logic+tests)

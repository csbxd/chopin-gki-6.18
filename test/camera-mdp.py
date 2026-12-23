"""Run the native query against the exact kernel dispatch and metadata."""
import runpy
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'chopin/chopin-cam-cmdq.h').read_text()
source = source[source.index('struct mdp_subsystem {'):source.index('static const struct file_operations')]
source = source.replace('#include "chopin-cmdq-data.h"', (root / 'chopin/chopin-cmdq-data.h').read_text())
probe = (root / 'test/camera-mdp.c').read_text()
checksum = probe[probe.index('static uint32_t checksum'):probe.index('int main(')]
security = (root/'test/camera-security.h').read_text()
iova = (root/'chopin/chopin-cam-iova.h').read_text()
security += iova[iova.index('static u32 mdp_display_sid('):iova.index('struct cam_iova_request {')]
link = (root/'chopin/chopin-cam-link.h').read_text()
events = link[link.index('static bool mdp_event_allowed('):link.index('static void __iomem *link_gate(')]
valid = (root/'chopin/chopin-cam-valid.h').read_text()
registers = valid[valid.index('static int dip_cq_thread('):valid.index('static bool mdp_write_reg_allowed(')]
run = (root/'chopin/chopin-cam-run.h').read_text()
codec = run[run.index('static int mdp_codec_submit('):run.index('static int preview_result(')]
code = r'''
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <stdlib.h>
typedef uint16_t u16;typedef uint8_t u8;
#define u64_to_user_ptr(x) ((void *)(uintptr_t)(x))
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define min_t(t,x,y) ((t)(x)<(t)(y)?(t)(x):(t)(y))
#define GFP_KERNEL 0
#define kcalloc(n,s,f) calloc(n,s)
#define kvcalloc(n,s,f) calloc(n,s)
#define kzalloc(n,f) calloc(1,n)
#define kfree(x) free(x)
typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;
#define __user
#define BIT(n) (1U<<(n))
#define BIT_ULL(n) (1ULL<<(n))
#define GENMASK(h,l) ((UINT32_MAX>>(31-(h))) & (UINT32_MAX<<(l)))
#define GENMASK_ULL(h,l) ((UINT64_MAX>>(63-(h))) & (UINT64_MAX<<(l)))
#define guard(x) (void)
#define get_user(v,p) ((p)?((v)=*(p),0):-EFAULT)
#define put_user(v,p) ((p)?(*(p)=(v),0):1)
#define copy_to_user(p,v,n) ((p)?(memcpy((p),(v),(n)),0):1)
#define copy_from_user(p,v,n) ((v)?(memcpy((p),(v),(n)),0):1)
#include <stddef.h>
#define container_of(p,t,f) ((t*)((char *)(p)-offsetof(t,f)))
#define capable(x) admin
struct inode {int dummy;};
struct miscdevice {int id;};
struct file {void *private_data;};
struct dma_buf {u32 size,refs;};
struct camera_mapping {u64 start;};
struct cam_iova_item {struct dma_buf *buf;u32 region;struct camera_mapping map;};
struct cam_heap {int map_lock;u32 map_count;size_t map_bytes;struct cam_iova_item *map_list;};
#define SZ_64M (64U<<20)
#define SZ_256M (256U<<20)
#define IS_ERR(x) ((uintptr_t)(x)>UINTPTR_MAX-4096)
#define PTR_ERR(x) ((long)(x))
#define dev_warn_ratelimited(dev,...) ((void)(dev))
static struct dma_buf media_buf={.size=4096};
static struct dma_buf *dma_buf_get(int fd){
 if(fd!=10)return (void *)(intptr_t)-EBADF;
 media_buf.refs++;return &media_buf;
}
static void dma_buf_put(struct dma_buf *b){assert(b->refs);b->refs--;}
static int mdp_map_buf(void *mdp,struct dma_buf *b,struct camera_mapping *map){
 assert(b->refs);map->start=0x250000000ULL;return 0;
}
static void cam_heap_unmap(struct cam_heap *h){
 while(h->map_count)dma_buf_put(h->map_list[--h->map_count].buf);
}
struct mutex {bool locked;};
static struct mutex transition_lock;
static bool module_loaded;
static int module_refs;
struct mutex *chopin_codec_transition_mutex(void){assert(module_refs);return &transition_lock;}
#define symbol_get(fn) (module_loaded?(module_refs++,&fn):NULL)
#define symbol_put(fn) do{assert(module_refs>0);module_refs--;}while(0)
#define mutex_init(p) (*(p)=0)
static void mutex_lock(struct mutex *m){assert(!m->locked);m->locked=true;}
static void mutex_unlock(struct mutex *m){assert(m->locked);m->locked=false;}
struct cam {int lock,dev,fault,restore_error;bool pm_suspended_live;};
static int cam_pm_restore_locked(struct cam *c){
 if(c->restore_error)return c->restore_error;
 c->pm_suspended_live=false;return 0;
}
#define __iomem
''' + link[link.index('#define MDP_UNIT_COUNT'):link.index('};',link.index('struct preview_link {'))+3] + r'''
#define lower_32_bits(x) ((u32)(x))
struct receiver {bool armed,chart,live,execute,held;struct cam *cam;struct cam_heap *heap;
 struct preview_link *link;void *mdp;};
#define kfree_sensitive(x) free(x)
#define kvfree_sensitive(x,sz) free(x)
#define U32_MAX UINT32_MAX
static bool cq_mapped(struct cam_heap *h,u32 value){return h && value==0x50000000;}
static bool admin,camera;
static bool camera_uid(void){return camera;}
''' + checksum + security + source + events + registers + codec + r'''
static int preview_submit(struct mdp_file *f,const struct mdp_submit *s,
                          const struct mdp_op *ops,void *data){return -EOPNOTSUPP;}
int main(void) {
 struct cam_iova_item maps[4]={};
 struct cam cam={};struct cam_heap h={.map_list=maps};
 struct receiver r={.heap=&h,.cam=&cam};struct mdp_discovery m={.r=&r};
 struct file f={&m.misc};
 struct mdp_info copy={};
 u32 caps=0;
 _Static_assert(sizeof(copy)==6032,"paired layout");
 assert(mdp_info_open(NULL,&f)==-EACCES);
 camera=true;
 assert(mdp_info_open(NULL,&f)==-EHOSTDOWN);
 r.armed=r.chart=true;
 assert(!mdp_info_open(NULL,&f)&&m.users==1);
 assert(mdp_info_ioctl(&f,MDP_GET_DATA,0)==-EFAULT);
 assert(mdp_info_ioctl(&f,MDP_GET_CAPS,0)==-EFAULT);
 assert(!mdp_info_ioctl(&f,_IOW('x',11,struct mdp_info),(uintptr_t)&copy));
 assert(!mdp_info_ioctl(&f,_IOW('x',10,int),(uintptr_t)&caps)&&caps==1);
 assert(checksum(&copy,sizeof(copy))==0xd14db542);
 assert(checksum(copy.event,sizeof(copy.event))==0x06d86da4);
 assert(checksum(copy.subsys,sizeof(copy.subsys))==0xb31170f3);
 for(int i=0;i<256;i++)assert(mdp_info_ioctl(&f,_IO('x',i),0)==-ENOTTY);
 assert(m.denied==256&&m.reads==1&&m.caps==1);
 struct mdp_readback rb={0};
 struct file g={&m.misc};
 assert(!mdp_info_open(NULL,&g));
 assert(mdp_info_ioctl(&f,MDP_RB_ALLOC,(uintptr_t)&rb)==-EINVAL);
 rb.count=4097;assert(mdp_info_ioctl(&f,MDP_RB_ALLOC,(uintptr_t)&rb)==-EINVAL);
 rb.count=40;
 for(int i=0;i<512;i++){
  assert(!mdp_info_ioctl(&f,MDP_RB_ALLOC,(uintptr_t)&rb)&&rb.start==(i<<16));
  assert(mdp_info_ioctl(&g,MDP_RB_FREE,(uintptr_t)&rb)==-EINVAL);
 }
 assert(mdp_info_ioctl(&f,MDP_RB_ALLOC,(uintptr_t)&rb)==-ENOSPC);
 assert(m.live==512&&m.allocated==512&&!m.freed);
 assert(!mdp_info_ioctl(&f,MDP_RB_FREE,(uintptr_t)&rb)&&m.live==511);
 assert(mdp_info_ioctl(&f,MDP_RB_FREE,(uintptr_t)&rb)==-EINVAL);
 struct mdp_op items[67]={{.op=8,.engine=18},[66]={.op=3}};
 items[3].value=0x50000000;items[4].value=0xdead1234;items[4].mask=0xabcdef12;
 struct mdp_submit job={.count=67,.records=(uintptr_t)items,.flags=12};
 assert(mdp_info_ioctl(&f,MDP_SUBMIT,(uintptr_t)&job)==-EOPNOTSUPP);
 assert(m.op_mask==265&&m.meta_count==67&&m.flags==12&&m.units==0x40001&&!job.job);
 assert(m.plan_count==67&&m.plan[3]==8&&m.plan[4]==0x2a&&m.plan[66]==0x30000000u);
 job.secure=1;assert(mdp_info_ioctl(&f,MDP_SUBMIT,(uintptr_t)&job)==-EINVAL);
 assert(m.rejected==2&&m.submitted==1&&!job.job&&m.job_size==336);
 struct mdp_wait wait={.job=1};
 assert(mdp_info_ioctl(&f,MDP_WAIT,(uintptr_t)&wait)==-EACCES);
 r.execute=true;assert(mdp_info_ioctl(&f,MDP_WAIT,(uintptr_t)&wait)==-ENOENT);
 ((struct mdp_file *)f.private_data)->completed[0]=1;
 assert(mdp_info_ioctl(&g,MDP_WAIT,(uintptr_t)&wait)==-ENOENT);
 u32 rbid=0, rbval=0;
 ((struct mdp_file *)f.private_data)->slots[0].data[0]=0x12345678;
 wait.count=1;wait.ids=(uintptr_t)&rbid;wait.values=(uintptr_t)&rbval;
 assert(!mdp_info_ioctl(&f,MDP_WAIT,(uintptr_t)&wait)&&m.waits==1&&rbval==0x12345678);
 assert(mdp_info_ioctl(&f,MDP_WAIT,(uintptr_t)&wait)==-ENOENT);
 struct mdp_read_readback rbreq={.count=1,.ids=(uintptr_t)&rbid,.values=(uintptr_t)&rbval};
 rbval=0;assert(!mdp_info_ioctl(&f,MDP_RB_READ,(uintptr_t)&rbreq)&&rbval==0x12345678);
 struct dma_buf buf={.size=640*720};
 h.map_count=1;h.map_list[0].buf=&buf;h.map_list[0].map.start=0x250000000ULL;
 struct preview_scan scan={.base=0x50000000,.chroma=0x50000000+640*480,
  .b={.stride=640,.c_stride=640}};
 struct mdp_op enable={.engine=17,.offset=0x7c,.mask=1,.value=1};
 for(int i=0;i<3;i++){
  scan.offset=scan.c_offset=i*224;scan.target=(480<<16)|(i==2?192:224);
  preview_measure(&h,&scan,&enable);
 }
 assert(scan.b.checked==7&&scan.b.layout==7&&scan.b.last==640);
 assert(!preview_span(&h,scan.chroma,0,640*240+1));
 assert(!preview_span(&h,scan.base,UINT32_MAX,2));
 h.map_list[0].region=7;assert(!preview_span(&h,scan.base,0,1));
 assert(!mdp_info_release(NULL,&g)&&m.users==1);
 camera=false;
 assert(mdp_info_ioctl(&f,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
 assert(!mdp_info_release(NULL,&f)&&!m.users);
 assert(m.freed==512&&!m.live);f.private_data=&m.misc;
 r.armed=r.chart=false;admin=true;
 assert(!mdp_info_open(NULL,&f)&&!mdp_info_release(NULL,&f)&&!m.users);
 admin=false;r.armed=r.live=true;
 struct preview_link link={};r.link=&link;link.unit[1]=&cam;
 struct file media={&m.misc},display={&m.misc},camera_fd={&m.misc};
 camera=true;assert(!mdp_info_open(NULL,&camera_fd));camera=false;
 caller.uid=1046;assert(!mdp_info_open(NULL,&media));
 caller.uid=1000;
 for(u32 sid=0;sid<=ARRAY_SIZE(contexts);sid++){
  if(sid>=1&&sid<=3)continue;
  caller.sid=sid;assert(mdp_info_open(NULL,&display)==-EACCES);
 }
 struct mdp_op op={.op=8,.engine=1,.offset=0xf00,.value=10};
 job=(struct mdp_submit){.count=1,.records=(uintptr_t)&op};
 for(u32 sid=1;sid<=3;sid++){
  caller=(struct cred){1001,sid};display.private_data=&m.misc;
  assert(mdp_info_open(NULL,&display)==-EACCES);
  caller.uid=1000;cam.pm_suspended_live=true;cam.restore_error=-EIO;
  assert(mdp_info_open(NULL,&display)==-EIO);
  cam.restore_error=0;assert(!mdp_info_open(NULL,&display)&&!cam.pm_suspended_live);
  assert(m.media_users==2&&m.users==3);
  assert(!mdp_info_ioctl(&display,MDP_GET_CAPS,(uintptr_t)&caps)&&caps==1);
  assert(mdp_info_ioctl(&media,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
  assert(mdp_info_ioctl(&camera_fd,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
  module_loaded=false;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&job)==-ENODEV);
  module_loaded=true;op.value=11;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&job)==-EBADF);
  op.value=10;op.mask=4096;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&job)==-ERANGE);
  op.mask=0;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&job)==-EINVAL);
  assert(!media_buf.refs&&!module_refs&&!transition_lock.locked&&!job.job);
  /* Length-table addresses are DMA registers too. A bare write
   * must fail before any MMIO, and FD bounds must be checked. */
  for (int off=0xf20;off<=0xf28;off+=8) {
   struct mdp_op meta={.op=0,.engine=1,.offset=off,.mask=U32_MAX,.value=0x50000000};
   struct mdp_submit compressed={.count=1,.records=(uintptr_t)&meta};
   assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&compressed)==-EOPNOTSUPP);
   meta.op=8;meta.value=10;meta.mask=4096;
   assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&compressed)==-ERANGE);
   meta.mask=0;
   /* The import succeeded, but this isolated op has no WROT or EOF. */
   assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&compressed)==-EINVAL);
   assert(!media_buf.refs&&!module_refs&&!transition_lock.locked&&!compressed.job);
  }
  /* A decoder can pass the same FD for both UFO planes with the Y
   * allocation size repeated for C. Only SRC_END_1 may be bounded. */
  struct mdp_op table[]={
   {.op=8,.engine=1,.offset=0xf20,.value=10,.mask=3840},
   {.op=8,.engine=1,.offset=0xf28,.value=10,.mask=3968},
   {.op=8,.engine=1,.offset=0x108,.value=10,.mask=4608},
  };
  struct mdp_submit ranges={.count=3,.records=(uintptr_t)table};
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&ranges)==-EINVAL);
  table[2].offset=0xf08;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&ranges)==-ERANGE);
  table[2].offset=0x108; table[2].mask=U32_MAX;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&ranges)==-ERANGE);
  table[2].mask=4096; ranges.records=(uintptr_t)&table[2]; ranges.count=1;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&ranges)==-EINVAL);
  table[2].mask++;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&ranges)==-ERANGE);
  assert(!media_buf.refs&&!module_refs&&!transition_lock.locked&&!ranges.job);
  caller.sid=sid%3+1;
  assert(mdp_info_ioctl(&display,MDP_SUBMIT,(uintptr_t)&job)==-EACCES);
  caller.sid=sid;caller.uid=1046;
  assert(mdp_info_ioctl(&display,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
  assert(!mdp_info_ioctl(&media,MDP_GET_CAPS,(uintptr_t)&caps));
  camera=true;caller.uid=1047;
  assert(mdp_info_ioctl(&display,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
  assert(mdp_info_ioctl(&media,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
  camera=false;assert(!mdp_info_release(NULL,&display));
 }
 assert(!mdp_info_release(NULL,&media)&&!mdp_info_release(NULL,&camera_fd));
 assert(!m.users&&!m.media_users&&!contexts_held);
 puts("MDP layout, 256 unknown commands, 512 private slots, metadata redaction and job refusal passed.");
}
'''
runpy.run_path(str(root / 'test/camera-domain.py'))['run'](code)

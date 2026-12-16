"""Check the 64-bit legacy camera heap interface with reference-counted test buffers."""
from pathlib import Path
import subprocess
import tempfile

source=(Path(__file__).resolve().parents[1]/'chopin/chopin-cam-heap.h').read_text()
implementation=source[source.index('struct cam_ion_alloc {'):source.index('static const struct file_operations')]
setup=r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
typedef uint32_t u32; typedef int32_t s32; typedef uint64_t u64;
typedef int atomic_t;
#define atomic_inc(v) (++*(v))
#define atomic_dec(v) (--*(v))
#define atomic_set(v,n) (*(v)=(n))
#define atomic_or(n,v) (*(v)|=(n))
#define atomic_cmpxchg(v,a,b) do { if (*(v)==(a)) *(v)=(b); } while (0)
#define guard(name) (void)
#define __user
#define u64_to_user_ptr(a) ((void *)(uintptr_t)(a))
#define min_t(t,x,y) ((t)(x)<(t)(y)?(t)(x):(t)(y))
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(x[0]))
#define BIT(n) (1U<<(n))
#define PAGE_SIZE 4096U
#define SZ_64M (64U<<20)
#define SZ_128M (128U<<20)
#define SZ_512M (512U<<20)
#define U32_MAX UINT32_MAX
#define is_power_of_2(x) ((x)!=0 && !((x)&((x)-1)))
#define container_of(p,t,f) ((t *)((char *)(p)-offsetof(t,f)))
#define IS_ERR(x) ((uintptr_t)(x)>UINTPTR_MAX-4096)
#define PTR_ERR(x) ((long)(x))
#define kzalloc(x,k) calloc(1,x)
#define kfree free
#define kfree_sensitive free
#define READ_ONCE(x) (x)
#define mutex_init(m) (void)(m)
#define DMA_BIDIRECTIONAL 0
#define GFP_KERNEL 0
struct miscdevice {int id;};
struct mutex {int dummy;};
struct file {void *private_data;};
struct inode {int dummy;};
struct dma_buf {size_t size;int refs;struct dma_buf *file;const char *exp_name;};
#define file_count(f) ((f)->refs)
struct platform_device {int dev;};
struct cam_mdp {bool test_ok,pm_on;struct platform_device *post[3],**raw_clients,**controller_clients;u32 post_refs;};
struct camera_mapping {u64 start;};
static int pinned;
static int mdp_map_buf(struct cam_mdp *m,struct dma_buf *b,struct camera_mapping *item){
 assert(m->test_ok && m->pm_on && b->refs);
 item->start=0x298000000ULL; pinned++;return 0;
}
static int mdp_map_for(struct cam_mdp *m,int *d,struct dma_buf *b,struct camera_mapping *item){
 assert(m->post_refs==7 && (d==&m->post[0]->dev || d==&m->post[2]->dev));
 return mdp_map_buf(m,b,item);
}
static void mdp_unmap_buf(struct camera_mapping *item){assert(item->start&&pinned);item->start=0;pinned--;}
#define CCU_CTRL_START 0x244000000ULL
#define CCU_DDR_START 0x240000000ULL
static int camera_map_for(struct cam_mdp *m,int *dev,struct dma_buf *b,struct camera_mapping *map,u64 base){
 assert(dev==&m->controller_clients[base==CCU_CTRL_START]->dev);
 assert(base==CCU_CTRL_START||base==CCU_DDR_START);
 map->start=base+0x80000;pinned++;return 0;
}
struct dma_heap {const char *name;};
struct idr {void *map[513];};
static bool authorized,fail_copy;
static int in_use, held_fd;
static struct dma_buf *installed;
static struct dma_heap sys;
static bool camera_uid(void){return authorized;}
static int copy_from_user(void *d, const void *s, size_t n){if(!s)return 1;memcpy(d,s,n);return 0;}
static int copy_to_user(void *d,const void *s,size_t n){if(!d||fail_copy)return 1;memcpy(d,s,n);return 0;}
#define get_user(v,p) copy_from_user(&(v),(p),sizeof(v))
static void idr_init(struct idr *t){memset(t,0,sizeof(*t));}
static int idr_alloc(struct idr *t,void *b,int from,int to,int flags){
 for(int i=from;i<to;i++)if(!t->map[i]){t->map[i]=b;return i;}
 return -ENOSPC;
}
static void *idr_find(struct idr *t,unsigned int i){return i<513?t->map[i]:NULL;}
static void *idr_remove(struct idr *t,int i){
 void *b=idr_find(t,i);if(b)t->map[i]=NULL;return b;
}
static void *idr_get_next(struct idr *t,int *i){
 while(*i<513 && !t->map[*i])++*i;
 return idr_find(t,*i);
}
static void idr_destroy(struct idr *t){int i=0;assert(!idr_get_next(t,&i));}
static struct dma_heap *dma_heap_find(const char *name){sys.name=name;return &sys;}
static struct dma_buf *dma_heap_buffer_alloc(struct dma_heap *h,size_t n,u32 flags,u64 hflags){
 assert(flags==(O_CLOEXEC|O_RDWR)&&!hflags);
 struct dma_buf *b=calloc(1,sizeof(*b));
 b->size=(n+4095)&~4095UL;b->refs=1;b->file=b;b->exp_name=h->name;in_use++;return b;
}
static void dma_heap_put(struct dma_heap *h){}
static void dma_buf_put(struct dma_buf *b){assert(b->refs>0);if(!--b->refs){free(b);in_use--;}}
static void get_dma_buf(struct dma_buf *b){assert(b->refs>0);b->refs++;}
static struct dma_buf *dma_buf_get(int fd){
 if(fd!=10||!installed)return (struct dma_buf *)(intptr_t)-EBADF;
 get_dma_buf(installed);return installed;
}
static int get_unused_fd_flags(int flags){assert(!held_fd && flags==O_CLOEXEC);held_fd=10;return 10;}
static void put_unused_fd(int fd){assert(held_fd==fd);held_fd=0;}
static void fd_install(int fd,struct dma_buf *f){assert(held_fd==fd&&!installed);installed=f;}
static int dma_buf_begin_cpu_access(struct dma_buf *b,int dir){assert(b==installed);return 0;}
static int dma_buf_end_cpu_access(struct dma_buf *b,int dir){assert(b==installed);return 0;}
'''
tests=r'''
#define call(file,op,data) cam_heap_ioctl(&(file),(op),(uintptr_t)&(data))
int main(void){
 _Static_assert(sizeof(struct cam_ion_alloc)==32 && sizeof(struct cam_ion_query)==24 &&
                sizeof(struct cam_ion_custom)==16 && sizeof(struct cam_ion_heap)==52,"ABI");
 struct cam_heap h={0};
 struct cam_mdp mdp={.test_ok=true,.pm_on=true};
 struct cam_iova_item list[CAM_IOVA_LIMIT]={};
 h.map_list=list;
 struct file f={&h.dev},g={&h.dev},app={&h.dev};
 assert(cam_heap_open(NULL,&f)==-ENODEV);h.online=true;
 /* Non-camera app (e.g. MediaCodec C2AllocatorIon) can use system heap but never CI_CUSTOM */
 assert(!cam_heap_open(NULL,&app) && h.clients==1);
 struct cam_ion_alloc app_a={.length=4096,.heaps=BIT(12)};
 assert(call(app,CI_ALLOC,app_a)==-EOPNOTSUPP);
 app_a.heaps=U32_MAX; app_a.flags=BIT(16)|3;
 assert(!call(app,CI_ALLOC,app_a) && !call(app,CI_FREE,app_a.handle));
 app_a.flags=BIT(17);
 assert(call(app,CI_ALLOC,app_a)==-EOPNOTSUPP);
 app_a.heaps=BIT(0); app_a.flags=0;
 assert(!call(app,CI_ALLOC,app_a) && !call(app,CI_FREE,app_a.handle));
 struct cam_ion_custom app_c={.type=1,.data=0};
 assert(call(app,CI_CUSTOM,app_c)==-EACCES);
 assert(!cam_heap_close(NULL,&app) && !h.clients);
 authorized=true;
 assert(!cam_heap_open(NULL,&f) && !cam_heap_open(NULL,&g) && h.clients==2);
 struct cam_ion_query q={};
 assert(!call(f,CI_QUERY,q) && q.count==3);
 struct cam_ion_heap items[3]={};
 q.heaps=(uintptr_t)items;
 assert(!call(f,CI_QUERY,q)&&items[0].id==12&&items[1].id==10&&items[2].id==0);
 struct cam_ion_alloc a={.length=1,.heaps=BIT(13)};
 assert(call(f,CI_ALLOC,a)==-EOPNOTSUPP);
 a.heaps=BIT(12);a.align=3;assert(call(f,CI_ALLOC,a)==-EINVAL);
 a.align=4096; a.length=UINT64_MAX;assert(call(f,CI_ALLOC,a)==-EINVAL);
 a.length=65536;fail_copy=true;assert(call(f,CI_ALLOC,a)==-EFAULT && !in_use);
 fail_copy=false;assert(!call(f,CI_ALLOC,a)&&in_use==1);
 struct cam_ion_name name={.code=4,.name="test"};
 struct cam_ion_custom opt={.type=0,.data=(uintptr_t)&name};
 assert(!call(f,CI_CUSTOM,opt) && h.named==1);
 struct cam_ion_label label={.code=1,.handle=a.handle,.name="test2",.values={1,2,3,4}};
 opt.type=1;opt.data=(uintptr_t)&label;
 assert(call(g,CI_CUSTOM,opt)==-EINVAL);
 assert(!call(f,CI_CUSTOM,opt) && h.labeled==1);
 memset(label.name,0,sizeof(label.name));label.code=2;label.values[1]=0;
 assert(!call(f,CI_CUSTOM,opt)&&!strcmp(label.name,"test2")&&label.values[1]==2);
 struct cam_ion_fd req={.handle=a.handle};
 assert(call(g,CI_SHARE,req)==-EINVAL);
 fail_copy=true;assert(call(f,CI_MAP,req)==-EFAULT && !held_fd);
 fail_copy=false;assert(!call(f,CI_SHARE,req)&&req.fd==10&&installed->refs==2);
 assert(!call(f,CI_FREE,a.handle) && installed->refs==1);
 assert(call(f,CI_FREE,a.handle)==-EINVAL);
 assert(!call(g,CI_SYNC,req) && installed->refs==1);
 fail_copy=true;assert(call(g,CI_IMPORT,req)==-EFAULT && installed->refs==1);
 fail_copy=false;assert(!call(g,CI_IMPORT,req)&&installed->refs==2);
 struct cam_ion_fd again=req;
 assert(!call(g,CI_IMPORT,again)&&again.handle==req.handle&&installed->refs==2);
 assert(!call(g,CI_FREE,again.handle)&&installed->refs==2);
 struct cam_cache_range cache={.handle=req.handle,.length=65536,.op=2};
 struct cam_ion_custom sync={.type=0,.data=(uintptr_t)&cache};
 assert(!call(g,CI_CUSTOM,sync)&&h.syncs==2);
 cache.length++;assert(call(g,CI_CUSTOM,sync)==-EINVAL);
 cache.length=4;cache.op=7;assert(call(g,CI_CUSTOM,sync)==-EINVAL);
 assert(call(f,CI_CUSTOM,sync)==-EINVAL);
 struct cam_iova_request io={.code=8,.handle=req.handle,.port=416};
 opt.data=(uintptr_t)&io;
 assert(call(g,CI_CUSTOM,opt)==-EOPNOTSUPP && !pinned);
 h.mdp=&mdp;mdp.pm_on=false;
 assert(call(g,CI_CUSTOM,opt)==-EHOSTDOWN && !pinned);
 mdp.pm_on=true;io.security=1;
 assert(call(g,CI_CUSTOM,opt)==-EOPNOTSUPP && !pinned);
 io.security=0;io.port=448;
 assert(call(g,CI_CUSTOM,opt)==-EHOSTDOWN && !pinned);
 io.port=425;assert(call(g,CI_CUSTOM,opt)==-EOPNOTSUPP && !pinned);
 int nports=0;
 for(int j=-10;j<1024;j++)nports+=cam_memory_endpoint(j)>=0;
 assert(nports==106&&cam_memory_endpoint(426)<0&&cam_memory_endpoint(452)<0);
 assert(cam_memory_endpoint(306)==5&&cam_memory_endpoint(313)==5&&cam_memory_endpoint(305)<0&&cam_memory_endpoint(314)<0);
 assert(cam_memory_endpoint(644)==9&&cam_memory_endpoint(645)==9&&cam_memory_endpoint(643)<0);
 struct platform_device post={.dev=9}, ipe={.dev=20};
 io.port=288;
 assert(call(g,CI_CUSTOM,opt)==-EHOSTDOWN && !pinned && h.rejected_port==288);
 mdp.post[0]=&post;mdp.post[2]=&ipe;mdp.post_refs=3;
 assert(call(g,CI_CUSTOM,opt)==-EHOSTDOWN && !pinned);
 mdp.post_refs=7;
 h.map_bytes=CAM_IOVA_BYTES-65535;
 assert(call(g,CI_CUSTOM,opt)==-ENOMEM && h.map_denials==1 && !pinned && !h.peak_bytes);
 h.map_bytes=SZ_128M;
 assert(!call(g,CI_CUSTOM,opt)&&h.post_iovas==1&&pinned==1);
 assert(h.peak_bytes==SZ_128M+65536 && h.peak_count==1);
 h.map_bytes-=SZ_128M;
 io.port=644;
 assert(!call(g,CI_CUSTOM,opt)&&h.post_iovas==2&&pinned==1);
 io.coherent=1;
 assert(call(g,CI_CUSTOM,opt)==-EOPNOTSUPP);
 io.coherent=0;
 io.port=416;
 assert(!call(g,CI_CUSTOM,opt) && io.address==0x298000000ULL && io.length==65536);
 assert(!call(g,CI_CUSTOM,opt) && pinned==1 && h.iovas==4 && h.map_bytes==65536);
 struct platform_device *raw[4]={&post,&post,&post,&post};
 mdp.raw_clients=raw;
 io.port=514;
 assert(!call(g,CI_CUSTOM,opt)&&pinned==1&&h.raw_iovas==1&&h.post_iovas==2);
 mdp.raw_clients=NULL;
 assert(call(g,CI_CUSTOM,opt)==-EHOSTDOWN);
 io.port=704;io.coherent=1;
 assert(call(g,CI_CUSTOM,opt)==-EHOSTDOWN&&h.rejected_port==704);
 mdp.controller_clients=raw;
 assert(call(g,CI_CUSTOM,opt)==-EXDEV);
 io.port=736;assert(call(g,CI_CUSTOM,opt)==-EXDEV);
 io.port=416;assert(call(g,CI_CUSTOM,opt)==-EOPNOTSUPP);
 io.coherent=0;
 io.port=416;
 assert(!cam_heap_reclaim(&h,false) && pinned==1 && h.map_count==1);
 dma_buf_put(installed);installed=NULL;held_fd=0;
 assert(!call(g,CI_FREE,req.handle)&&in_use==1);
 assert(call(g,CI_CUSTOM,opt)==-EINVAL);
 assert(cam_heap_reclaim(&h,false)==1 && !pinned && !h.map_count && !h.map_bytes && !in_use);
 cam_heap_unmap(&h);assert(!pinned&&!h.map_count&&!h.map_bytes&&!in_use);
 for(int i=0;i<512;i++)assert(!call(g,CI_ALLOC,a));
 assert(call(g,CI_ALLOC,a)==-ENOSPC && in_use==512);
 a.length=SZ_64M;a.flags=1;
 for(int i=0;i<8;i++)assert(!call(f,CI_ALLOC,a));
 assert(call(f,CI_ALLOC,a)<0 && in_use==520);
 u32 sub[5]={8,0,0,0,321};
 struct cam_ion_custom extra={.type=1,.data=(uintptr_t)sub};
 assert(call(f,CI_CUSTOM,extra)==-EOPNOTSUPP && (h.mm_ops&BIT(8)) && h.last_port==321);
 assert(h.rejected_port==321 && h.rejected_sub==8);
 h.online=false;assert(call(f,CI_FREE,a.handle)==-ENODEV);
 assert(!cam_heap_close(NULL,&f)&&!cam_heap_close(NULL,&g));
 assert(!in_use&&!h.clients&&!h.active&&!held_fd&&!installed);
 puts("camera heap ownership, limits, import/export and copy fault cleanup passed");
}
'''
with tempfile.TemporaryDirectory() as scratch:
    exe=Path(scratch)/'heap'
    subprocess.run(['cc','-Wall','-Werror','-O2','-fsanitize=undefined','-fno-sanitize-recover=all',
                    '-I',Path(__file__).resolve().parents[1]/'chopin',
                    '-o',exe,'-xc','-'],input=setup+implementation+tests,text=True,check=True)
    subprocess.run([exe],check=True)

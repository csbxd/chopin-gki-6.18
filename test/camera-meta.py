"""Exercise the exact camera gralloc metadata bridge against model DMA-BUFs."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
src = (root / 'chopin/chopin-cam-meta.h').read_text()
src = src[src.index('struct cam_ge_package'):src.index('static int cam_ge_open(')]
code = r'''
#include <sys/ioctl.h>
#include <stdint.h>
#include <errno.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
typedef uint32_t u32; typedef int32_t s32; typedef uint64_t u64;
struct file { int refs; };
struct dma_buf {unsigned int size; struct file *file; const char *exp_name;};
struct mutex {int id;};
struct cam_iova_item { struct dma_buf *buf; u32 region; };
struct cam_heap { struct mutex map_lock; struct cam_iova_item map_list[16]; u32 map_count; };
struct receiver { struct cam_heap *heap; u32 ge_users; };
static struct file files[134];
static struct dma_buf buffers[134];
static long file_count(struct file *f) { return f->refs; }
static struct dma_buf *dma_buf_get(int fd) {
 if(fd<0||fd>=134)return NULL;
 buffers[fd].file->refs++;
 return &buffers[fd];
}
static void get_dma_buf(struct dma_buf *b){b->file->refs++;}
static void dma_buf_put(struct dma_buf *b){assert(b->file->refs>0);b->file->refs--;}
#define IS_ERR(b) (!(b))
#define PTR_ERR(b) -EBADF
#define __user
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define SZ_64M (64U<<20)
#define SZ_256M (256U<<20)
#define READ_ONCE(x) (x)
#define guard(x) (void)
#define mutex(m) (m)
#define u64_to_user_ptr(p) ((void *)(uintptr_t)(p))
#define copy_to_user(p,v,s) ((p)?(memcpy((p),(v),(s)),0):1)
#define copy_from_user(v,p,s) ((p)?(memcpy((v),(p),(s)),0):1)
#define scoped_guard(t,p) if(p)
''' + src + r'''
int main(void){
 _Static_assert(CAM_GE_READ==0xc0286765u && CAM_GE_WRITE==0xc0286766u,"64-bit bridge");
 _Static_assert(sizeof(struct cam_ge_reply)==68,"reply");
 struct cam_heap heap={};
 struct receiver rx={.heap=&heap,.ge_users=1};
 struct cam_ge_client a={.r=&rx},b={.r=&rx};
 struct {struct cam_ge_query query;u32 values[16];} request={{0,2,0,16},{0}};
 struct cam_ge_reply reply={};
 struct cam_ge_package wr={CAM_GE_WRITE,40,(uintptr_t)&request,80,0,(uintptr_t)&reply,4,0};
 struct cam_ge_package rd={CAM_GE_READ,40,(uintptr_t)&request,16,0,(uintptr_t)&reply,68,0};
 /* Live userspace fds start with refcount 1 */
 for(int i=0;i<134;i++){files[i].refs=1;buffers[i]=(struct dma_buf){4096,&files[i],i&1?"system":"system-uncached"};}
 for(int i=0;i<16;i++)request.values[i]=i+42;
 assert(!cam_ge_access(&a,CAM_GE_READ,&rd)&&!reply.status&&!reply.values[0]&&!a.count);
 assert(!cam_ge_access(&a,CAM_GE_WRITE,&wr)&&a.count==1&&files[0].refs==2);
 assert(!cam_ge_access(&a,CAM_GE_READ,&rd)&&!memcmp(request.values,reply.values,64));
 assert(!cam_ge_access(&b,CAM_GE_READ,&rd)&&!reply.values[0]);
 request.query.fd=1;
 assert(!cam_ge_access(&a,CAM_GE_READ,&rd)&&!reply.values[0]);
 for(int i=0;i<256;i++){
   request.query.region=i;
   if(i!=2)assert(cam_ge_access(&a,CAM_GE_WRITE,&wr)==-EINVAL);
   request.query.region=2;request.query.count=i;
   if(i!=16)assert(cam_ge_access(&a,CAM_GE_WRITE,&wr)==-EINVAL);
   request.query.count=16;request.query.offset=i;
   if(i)assert(cam_ge_access(&a,CAM_GE_READ,&rd)==-EINVAL);
   request.query.offset=0;
   struct cam_ge_package wrong=wr;wrong.in_bytes=i;
   if(i!=80)assert(cam_ge_access(&a,CAM_GE_WRITE,&wrong)==-EINVAL);
   wrong=rd;wrong.out_bytes=i;
   if(i!=68)assert(cam_ge_access(&a,CAM_GE_READ,&wrong)==-EINVAL);
 }
 assert(cam_ge_access(&a,CAM_GE_READ,&wr)==-EINVAL);
 assert(cam_ge_access(&a,_IO('g',100),&rd)==-ENOTTY);
 request.query.fd=134;assert(cam_ge_access(&a,CAM_GE_READ,&rd)==-EBADF);
 request.query.fd=63;buffers[63].exp_name="other";
 assert(cam_ge_access(&a,CAM_GE_WRITE,&wr)==-EOPNOTSUPP&&files[63].refs==1);
 buffers[63].exp_name="system";
 /* Fill all 128 slots with live buffers -> 129th live buffer hits -ENOSPC */
 for(int i=1;i<128;i++){request.query.fd=i;assert(!cam_ge_access(&a,CAM_GE_WRITE,&wr));}
 assert(a.count==128&&a.bytes==128*4096);request.query.fd=128;
 assert(cam_ge_access(&a,CAM_GE_WRITE,&wr)==-ENOSPC&&files[128].refs==1);
 request.query.fd=0;request.values[0]=99;
 assert(!cam_ge_access(&a,CAM_GE_WRITE,&wr)&&!cam_ge_access(&a,CAM_GE_READ,&rd));
 assert(reply.values[0]==99&&a.count==128&&files[0].refs==2);
 /* Closing user fd on buffer 1 drops refs to 1 -> auto-reclaimed on next write */
 files[1].refs--;
 request.query.fd=128;
 assert(!cam_ge_access(&a,CAM_GE_WRITE,&wr)&&a.count==128&&files[1].refs==0&&files[128].refs==2);
 /* Fill 256 MiB with 4x 64 MiB live buffers -> 5th hits -ENOSPC */
 for(int i=0;i<4;i++){
  request.query.fd=129+i;buffers[129+i].size=SZ_64M;
  assert(!cam_ge_access(&b,CAM_GE_WRITE,&wr));
 }
 request.query.fd=133;buffers[133].size=SZ_64M;
 assert(cam_ge_access(&b,CAM_GE_WRITE,&wr)==-ENOSPC);
 /* Buffer 129 pinned by both cam_ge and cam_heap (refs=2 after user close) -> reclaimed! */
 heap.map_list[0]=(struct cam_iova_item){.buf=&buffers[129],.region=0};
 heap.map_count=1;
 files[129].refs++; /* heap ref */
 files[129].refs--; /* user closes fd -> refs==2 (ge + heap) */
 request.query.fd=133;
 assert(!cam_ge_access(&b,CAM_GE_WRITE,&wr)&&files[129].refs==1&&files[133].refs==2);
 while(a.count)dma_buf_put(a.records[--a.count].buf);
 while(b.count)dma_buf_put(b.records[--b.count].buf);
 files[129].refs--; /* heap drops its ref */
 for(int i=0;i<134;i++)assert(files[i].refs==(i==1||i==129?0:1));
 puts("SF metadata isolation, orphan/heap reclaim, 256 MiB cap, ABI and 1275 invalid lengths or ranges passed");
}
'''
runpy.run_path(str(root / 'test/camera-domain.py'))['run'](code)

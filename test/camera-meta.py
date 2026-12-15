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
struct dma_buf {unsigned int size; int refs; const char *exp_name;};
struct mutex {int id;};
static struct dma_buf buffers[66];
static struct dma_buf *dma_buf_get(int fd) {
 if(fd<0||fd>=66)return NULL;
 buffers[fd].refs++;
 return &buffers[fd];
}
static void get_dma_buf(struct dma_buf *b){b->refs++;}
static void dma_buf_put(struct dma_buf *b){assert(b->refs>0);b->refs--;}
#define IS_ERR(b) (!(b))
#define PTR_ERR(b) -EBADF
#define __user
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define SZ_64M (64U<<20)
#define SZ_128M (128U<<20)
#define u64_to_user_ptr(p) ((void *)(uintptr_t)(p))
#define copy_to_user(p,v,s) ((p)?(memcpy((p),(v),(s)),0):1)
#define copy_from_user(v,p,s) ((p)?(memcpy((v),(p),(s)),0):1)
#define scoped_guard(t,p) if(p)
''' + src + r'''
int main(void){
 _Static_assert(CAM_GE_READ==0xc0286765u && CAM_GE_WRITE==0xc0286766u,"64-bit bridge");
 _Static_assert(sizeof(struct cam_ge_reply)==68,"reply");
 struct cam_ge_client a={},b={};
 struct {struct cam_ge_query query;u32 values[16];} request={{0,2,0,16},{0}};
 struct cam_ge_reply reply={};
 struct cam_ge_package wr={CAM_GE_WRITE,40,(uintptr_t)&request,80,0,(uintptr_t)&reply,4,0};
 struct cam_ge_package rd={CAM_GE_READ,40,(uintptr_t)&request,16,0,(uintptr_t)&reply,68,0};
 for(int i=0;i<66;i++)buffers[i]=(struct dma_buf){4096,0,i&1?"system":"system-uncached"};
 for(int i=0;i<16;i++)request.values[i]=i+42;
 assert(!cam_ge_access(&a,CAM_GE_READ,&rd)&&!reply.status&&!reply.values[0]&&!a.count);
 assert(!cam_ge_access(&a,CAM_GE_WRITE,&wr)&&a.count==1&&buffers[0].refs==1);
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
 request.query.fd=66;assert(cam_ge_access(&a,CAM_GE_READ,&rd)==-EBADF);
 request.query.fd=63;buffers[63].exp_name="other";
 assert(cam_ge_access(&a,CAM_GE_WRITE,&wr)==-EOPNOTSUPP&&!buffers[63].refs);
 buffers[63].exp_name="system";
 for(int i=1;i<64;i++){request.query.fd=i;assert(!cam_ge_access(&a,CAM_GE_WRITE,&wr));}
 assert(a.count==64&&a.bytes==64*4096);request.query.fd=64;
 assert(cam_ge_access(&a,CAM_GE_WRITE,&wr)==-ENOSPC&&!buffers[64].refs);
 request.query.fd=0;request.values[0]=99;
 assert(!cam_ge_access(&a,CAM_GE_WRITE,&wr)&&!cam_ge_access(&a,CAM_GE_READ,&rd));
 assert(reply.values[0]==99&&a.count==64&&buffers[0].refs==1);
 for(int i=0;i<2;i++){
  request.query.fd=64+i;buffers[64+i].size=SZ_64M;
  assert(!cam_ge_access(&b,CAM_GE_WRITE,&wr));
 }
 request.query.fd=0;assert(cam_ge_access(&b,CAM_GE_WRITE,&wr)==-ENOSPC);
 while(a.count)dma_buf_put(a.records[--a.count].buf);
 while(b.count)dma_buf_put(b.records[--b.count].buf);
 for(int i=0;i<66;i++)assert(!buffers[i].refs);
 puts("SF metadata isolation, per-bridge size and lifetime, ABI and 1275 invalid lengths or ranges passed");
}
'''
runpy.run_path(str(root / 'test/camera-domain.py'))['run'](code)

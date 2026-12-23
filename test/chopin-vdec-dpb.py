"""Exercise the actual CAPTURE mapping owner without a phone or VDEC."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
header = (root / 'chopin/chopin-vdec-dpb.h').read_text().replace('#include <linux/refcount.h>', '')
src = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
struct device { int id; };
struct vm_area_struct { int tag; };
struct dma_buf { int refs; int id; };
struct vb2_buffer;
struct vb2_mem_ops {
 void *(*alloc)(struct vb2_buffer*,struct device*,unsigned long);
 void (*put)(void*);
 void *(*attach_dmabuf)(struct vb2_buffer*,struct device*,struct dma_buf*,unsigned long);
 void (*detach_dmabuf)(void*);
 int (*map_dmabuf)(void*);
 void (*unmap_dmabuf)(void*);
 void *(*cookie)(struct vb2_buffer*,void*);
 void *(*vaddr)(struct vb2_buffer*,void*);
 int (*mmap)(void*,struct vm_area_struct*);
 void (*prepare)(void*);
 void (*finish)(void*);
 struct dma_buf *(*get_dmabuf)(struct vb2_buffer*,void*,unsigned long);
 unsigned int (*num_users)(void*);
};
struct vb2_queue { const struct vb2_mem_ops *mem_ops; };
struct vb2_buffer {
 struct vb2_queue *vb2_queue;
 struct { struct dma_buf *dbuf; void *mem_priv; } planes[3];
};
struct mtk_video_dec_buf {
 bool used;
 struct { struct vb2_buffer vb2_buf; } vb;
 struct { unsigned int num_planes; struct { struct dma_buf *dmabuf; } fb_base[3]; } frame_buffer;
 struct chopin_capture *dpb[3];
};
typedef unsigned int refcount_t;
static void refcount_set(refcount_t *p,unsigned n){*p=n;}
static void refcount_inc(refcount_t *p){assert(*p);++*p;}
static unsigned refcount_read(refcount_t *p){return *p;}
static bool refcount_dec_and_test(refcount_t *p){assert(*p);return !--*p;}
#define IS_ERR_OR_NULL(p) (!(p)||(uintptr_t)(p)>UINTPTR_MAX-4095)
#define ERR_PTR(n) ((void*)(intptr_t)(n))
#define kzalloc(n,f) (fail_alloc ? NULL : calloc(1,(n)))
#define kfree free
static bool fail_alloc,fail_map;
static void get_dma_buf(struct dma_buf *d){assert(d->refs>0);++d->refs;}
static void dma_buf_put(struct dma_buf *d){assert(d->refs>0);--d->refs;}
struct backing { struct dma_buf *db; bool mapped; int cookie; };
static int alive,maps,unmaps;
static void *attach(struct vb2_buffer *vb,struct device *dev,struct dma_buf *d,unsigned long n){
 struct backing *b=calloc(1,sizeof(*b));
 b->db=d;b->cookie=d->id; ++alive;return b;
}
static void detach(void *p){
 struct backing *b=p;assert(!b->mapped&&b->db->refs);--alive;free(b);
}
static int map(void *p){
 struct backing *b=p;assert(!b->mapped);
 if(fail_map)return -EIO;
 b->mapped=true; ++maps;return 0;
}
static void unmap(void *p){
 struct backing *b=p;assert(b->mapped&&b->db->refs);b->mapped=false;++unmaps;
}
static void *cookie(struct vb2_buffer *vb,void *p){
 struct backing *b=p;assert(b->mapped);return &b->cookie;
}
static const struct vb2_mem_ops vb2_dma_contig_memops={
 .attach_dmabuf=attach,.detach_dmabuf=detach,.map_dmabuf=map,.unmap_dmabuf=unmap,.cookie=cookie,
};
""" + header + r"""
int main(void) {
 const struct vb2_mem_ops *op=&chopin_capture_ops;
 struct vb2_queue q={op};
 struct mtk_video_dec_buf s={0};
 struct vb2_buffer *vb=&s.vb.vb2_buf;
 vb->vb2_queue=&q;
 for(int round=0;round<1000;round++) {
  struct dma_buf old={1,round+1}, next={1,round+10000};
  void *a=op->attach_dmabuf(vb,NULL,&old,4096);
  assert(!op->map_dmabuf(a)); int *dma=op->cookie(vb,a);
  vb->planes[0].mem_priv=a; vb->planes[0].dbuf=&old;
  s.frame_buffer.num_planes=1; s.frame_buffer.fb_base[0].dmabuf=&old;
  chopin_dpb_hold(&s,0); s.used=true; chopin_dpb_hold(&s,0);
  if(round%2) chopin_dpb_drop(&s);
  op->unmap_dmabuf(a); op->detach_dmabuf(a);dma_buf_put(&old);
  void *b=op->attach_dmabuf(vb,NULL,&next,4096);
  assert(!op->map_dmabuf(b));vb->planes[0].dbuf=&next;vb->planes[0].mem_priv=b;
  if(!(round%2)){
   assert(alive==2&&old.refs==1&&*dma==round+1);
   assert(*(int*)op->cookie(vb,b)==round+10000);
   chopin_dpb_drop(&s);
  }
  chopin_dpb_drop(&s);
  assert(alive==1&&!old.refs&&!s.used&&!s.dpb[0]);
  op->unmap_dmabuf(b);op->detach_dmabuf(b);dma_buf_put(&next);
  assert(!next.refs&&!alive&&maps==unmaps);
 }
 struct dma_buf buf={1,7};
 fail_alloc=true;
 assert(IS_ERR_OR_NULL(op->attach_dmabuf(vb,NULL,&buf,4096)));
 assert(!alive&&buf.refs==1);
 fail_alloc=false;fail_map=true;
 void *x=op->attach_dmabuf(vb,NULL,&buf,4096);
 assert(op->map_dmabuf(x)==-EIO);op->detach_dmabuf(x);
 assert(maps==unmaps&&!alive&&buf.refs==1);
 puts("PASS 1000 CAPTURE index reuses, both release orders, duplicate DPB release, allocation and map errors");
}
"""
with tempfile.TemporaryDirectory() as td:
    exe = Path(td) / "test"
    subprocess.run([os.getenv("CC", "cc"), "-Wall", "-Werror", "-O1", "-x", "c",
                    "-fsanitize=address,undefined", "-", "-o", str(exe)], check=True,
                   text=True, input=src)
    subprocess.run([str(exe)], check=True)

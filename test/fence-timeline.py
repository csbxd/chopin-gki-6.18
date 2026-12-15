"""Host-only model of sync_file references around the driver's FIFO operations."""
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
source=(root/'chopin/chopin-present.c').read_text()
def cut(a,b):
    return source[source.index(a):source.index(b,source.index(a)+1)]

code=r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "chopin-present.h"
typedef uint32_t u32;
typedef uint64_t u64;
typedef int spinlock_t;
struct mutex {int n;};
struct dma_fence {int refs, signalled, error; u64 seq;};
struct inode {int n;};
struct file {int f_mode;void *private_data;struct dma_fence* f;};
struct sync_file {struct file* file;};
#define guard(kind) (void)
#define __user
#define READ_ONCE(x) (x)
#define GFP_KERNEL 0
#define FMODE_WRITE 1
#define spin_lock_init(x) (void)(x)
#define kzalloc(n, f) calloc(1,n)
#define copy_to_user(a,b,n) (!((a)) || !memcpy(a,b,n))
#define copy_from_user(a,b,n) (!((b)) || !memcpy(a,b,n))
''' + cut('struct scan_fence {','struct display {') + r'''
struct display {struct scan_timeline timeline;bool stopped;};
static struct file slots[64];
static struct sync_file returned;
static int next=0, leaks=0, handles=0, refuse=0;
static int get_unused_fd_flags(int flags){assert(flags==O_CLOEXEC);handles++;return next;}
static void put_unused_fd(int fd){assert(fd==next);handles--;}
static void fd_install(int fd,struct file* f){assert(&slots[fd]==f && fd==next);next++;}
static int scan_ops;
static void dma_fence_init(struct dma_fence* f,int* op,int* l,u64 ctx,u64 id){
 assert(op==&scan_ops && l && ctx==23); f->refs=1;f->seq=id;leaks++;
}
static void dma_fence_set_error(struct dma_fence* f,int err){assert(!f->signalled);f->error=err;}
static void dma_fence_signal(struct dma_fence* f){assert(!f->signalled);f->signalled=1;}
static void dma_fence_put(struct dma_fence* f){
 assert(f->refs>0);
 if (!--f->refs){assert(f->signalled);free(f);leaks--;}
}
static struct sync_file* sync_file_create(struct dma_fence* f){
 if (refuse) return NULL;
 f->refs++;slots[next].f=f;returned.file=&slots[next];return &returned;
}
static void fput(struct file* p){dma_fence_put(p->f);p->f=NULL;}
''' + cut('static long new_frame(', 'static int present_open(') + r'''
int main(void) {
 struct display d={.timeline={.claimed=true,.context=23}};
 struct file client={.f_mode=FMODE_WRITE,.private_data=&d};
 struct k10a_frame pending[12];
 refuse=1;assert(new_frame(&d,pending)==-ENOMEM);
 refuse=0;assert(new_frame(&d,NULL)==-EFAULT);
 assert(!leaks && !handles && !next && !d.timeline.issued);
 for (int i=0;i<4;i++) assert(!new_frame(&d,&pending[i]));
 assert(new_frame(&d,pending+4)==-EAGAIN);
 struct k10a_frame end={.id=2};
 assert(complete_frame(&d,&end)==-EINVAL && !d.timeline.completed);
 end.id=1;end.result=1;assert(complete_frame(&d,&end)==-EINVAL);
 for (int i=0;i<8;i++){
  assert(!slots[i].f->signalled && !slots[i+1].f->signalled);
  end.id=i+1;end.result=i==4 ? -EIO:0;
  assert(!complete_frame(&d,&end) && slots[i].f->signalled);
  assert(slots[i].f->error==end.result && !slots[i+1].f->signalled);
  assert(complete_frame(&d,&end)==-EINVAL);
  assert(!new_frame(&d,&pending[i+4]));
 }
 assert(!present_close(NULL,&client) && !d.timeline.claimed);
 for(int i=8;i<12;i++)
  assert(slots[i].f->signalled && slots[i].f->error==-ECANCELED);
 assert(d.timeline.issued==12 && d.timeline.completed==12 && d.timeline.cancelled==5);
 assert(d.timeline.full==1 && new_frame(&d,pending)==-ENODEV);
 for(int i=0;i<next;i++){fput(&slots[i]);handles--;}
 assert(!leaks && !handles);
 puts("Fences: ordered delivery, full queue, error, duplicate, close and cleanup passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    out=Path(tmp)/'timeline'
    subprocess.run(['cc','-Wall','-Werror','-O2','-std=gnu11','-I',root/'chopin',
                    '-x','c','-','-o',out],input=code,text=True,check=True)
    subprocess.run([out],check=True)

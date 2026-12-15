"""Run the native query against the exact kernel dispatch and metadata."""
import runpy
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / 'chopin/chopin-cam-cmdq.h').read_text()
source = source[source.index('struct mdp_subsystem {'):source.index('static const struct file_operations')]
source = source.replace('#include "chopin-cmdq-data.h"', (root / 'chopin/chopin-cmdq-data.h').read_text())
probe = (root / 'test/camera-mdp.c').read_text()
checksum = probe[probe.index('static uint32_t checksum'):probe.index('int main(')]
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
#define kzalloc(n,f) calloc(1,n)
#define kfree(x) free(x)
typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;
#define __user
#define BIT(n) (1U<<(n))
#define BIT_ULL(n) (1ULL<<(n))
#define guard(x) (void)
#define put_user(v,p) ((p)?(*(p)=(v),0):1)
#define copy_to_user(p,v,n) ((p)?(memcpy((p),(v),(n)),0):1)
#define copy_from_user(p,v,n) ((v)?(memcpy((p),(v),(n)),0):1)
#define container_of(p,t,f) ((t*)(p))
#define capable(x) admin
struct inode {int dummy;};
struct miscdevice {int id;};
struct file {void *private_data;};
struct cam_heap {int map_lock;};
struct receiver {bool armed,chart;struct {int lock;} *cam;struct cam_heap *heap;};
#define U32_MAX UINT32_MAX
static bool cq_mapped(struct cam_heap *h,u32 value){return h && value==0x50000000;}
static bool admin,camera;
static bool camera_uid(void){return camera;}
''' + checksum + source + r'''
int main(void) {
 struct cam_heap h={};struct receiver r={.heap=&h};struct mdp_discovery m={.r=&r};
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
 for(int i=0;i<256;i++){
  assert(!mdp_info_ioctl(&f,MDP_RB_ALLOC,(uintptr_t)&rb)&&rb.start==(i<<16));
  assert(mdp_info_ioctl(&g,MDP_RB_FREE,(uintptr_t)&rb)==-EINVAL);
 }
 assert(mdp_info_ioctl(&f,MDP_RB_ALLOC,(uintptr_t)&rb)==-ENOSPC);
 assert(m.live==256&&m.allocated==256&&!m.freed);
 assert(!mdp_info_ioctl(&f,MDP_RB_FREE,(uintptr_t)&rb)&&m.live==255);
 assert(mdp_info_ioctl(&f,MDP_RB_FREE,(uintptr_t)&rb)==-EINVAL);
 struct mdp_op items[67]={{.op=8,.engine=18},[66]={.op=3}};
 items[3].value=0x50000000;items[4].value=0xdead1234;items[4].mask=0xabcdef12;
 struct mdp_submit job={.count=67,.records=(uintptr_t)items,.flags=12};
 assert(mdp_info_ioctl(&f,MDP_SUBMIT,(uintptr_t)&job)==-EOPNOTSUPP);
 assert(m.op_mask==265&&m.meta_count==67&&m.flags==12&&m.units==0x40001&&!job.job);
 assert(m.plan_count==67&&m.plan[3]==8&&m.plan[4]==0x2a&&m.plan[66]==0x30000000u);
 job.secure=1;assert(mdp_info_ioctl(&f,MDP_SUBMIT,(uintptr_t)&job)==-EINVAL);
 assert(m.rejected==2&&m.submitted==1&&!job.job&&m.job_size==336);
 assert(!mdp_info_release(NULL,&g)&&m.users==1);
 camera=false;
 assert(mdp_info_ioctl(&f,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
 assert(!mdp_info_release(NULL,&f)&&!m.users);
 assert(m.freed==256&&!m.live);f.private_data=&m.misc;
 r.armed=r.chart=false;admin=true;
 assert(!mdp_info_open(NULL,&f)&&!mdp_info_release(NULL,&f)&&!m.users);
 puts("MDP layout, 256 unknown commands, 256 private slots, metadata redaction and job refusal passed.");
}
'''
runpy.run_path(str(root / 'test/camera-domain.py'))['run'](code)

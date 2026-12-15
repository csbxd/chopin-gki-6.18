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
typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;
#define __user
#define BIT(n) (1U<<(n))
#define BIT_ULL(n) (1ULL<<(n))
#define guard(x) (void)
#define put_user(v,p) ((p)?(*(p)=(v),0):1)
#define copy_to_user(p,v,n) ((p)?(memcpy((p),(v),(n)),0):1)
#define container_of(p,t,f) ((t*)(p))
#define capable(x) admin
struct inode {int dummy;};
struct miscdevice {int id;};
struct file {void *private_data;};
struct receiver {bool armed,chart;struct {int lock;} *cam;};
static bool admin,camera;
static bool camera_uid(void){return camera;}
''' + checksum + source + r'''
int main(void) {
 struct receiver r={};struct mdp_discovery m={.r=&r};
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
 camera=false;
 assert(mdp_info_ioctl(&f,MDP_GET_CAPS,(uintptr_t)&caps)==-EACCES);
 assert(!mdp_info_release(NULL,&f)&&!m.users);
 r.armed=r.chart=false;admin=true;
 assert(!mdp_info_open(NULL,&f)&&!mdp_info_release(NULL,&f)&&!m.users);
 puts("All 6032 MDP query bytes matched the paired CRC. Scope and 256 unknown commands checked.");
}
'''
runpy.run_path(str(root / 'test/camera-domain.py'))['run'](code)

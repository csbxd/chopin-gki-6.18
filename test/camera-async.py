"""Host test of MDP job publication, GCE command translation, WAIT and close."""
from pathlib import Path
import runpy

root=Path(__file__).resolve().parents[1]
mdp=runpy.run_path(str(root/'test/camera-mdp.py'))
prefix=mdp['code'].split("int main(void)")[0]
prefix=prefix.replace("struct cam {int lock,dev,", "struct cam {struct mutex lock;bool suspend_preparing;int dev,")
prefix=prefix.replace('#include "chopin-mdp-gce.h"', '')
source=(root/'chopin/chopin-cam-async.h').read_text()
code="#define CHOPIN_MDP_GCE 1\nstruct device;\n"+prefix.split("struct preview_link {")[0]
code+=(root/'chopin/chopin-mdp-gce.h').read_text()
code+="struct preview_link {"+prefix.split("struct preview_link {",1)[1]
code+=r'''
struct work_struct { void (*fn)(struct work_struct *); };
struct cmdq_pkt { unsigned int calls; };
struct cmdq_client { int unused; };
static int allocated,submitted,completed,fail_op,failed,stuck;
static struct cmdq_pkt *new_packet(struct cmdq_client *cl){
 allocated++;return calloc(1,sizeof(struct cmdq_pkt));
}
static void free_packet(struct cmdq_pkt *p){allocated--;free(p);}
static int event(struct cmdq_pkt *p,u16 e){assert(e<512);p->calls++;return 0;}
static int regop(struct cmdq_pkt *p,u32 addr,u32 val,u32 mask){
 assert(addr==0x1020 && mask==U32_MAX);p->calls++;return fail_op?-EINVAL:0;
}
static int submit(struct cmdq_pkt*p){
 assert(p->calls==3);submitted++; return failed?-EIO:0;
}
static const struct chopin_mdp_gce_ops api={
 .alloc=new_packet,.free=free_packet,.flush=submit,.write=regop,.poll=regop,
 .wait=event,.wait_no_clear=event,.clear=event,
};
#define IS_ERR_OR_NULL(x) (!(x)||IS_ERR(x))
#define INIT_WORK(w,cb) ((w)->fn=(cb))
#define queue_work(q,w) ((void)(w))
#define lockdep_assert_held(l) assert((l)->locked)
#define max(x,y) ((x)>(y)?(x):(y))
#define readl_poll_timeout(reg,v,c,d,n) ((v)=stuck,(c)?0:-ETIMEDOUT)
#define dev_err_ratelimited(dev,...) (void)(dev)
static int preview_open(struct preview_link*l){assert(!l->on);l->on=true;return 0;}
static int preview_close(struct preview_link*l){assert(l->on);l->on=false;return 0;}
static int preview_state(struct preview_link*l){return 0;}
static struct cam cam;
static void flush_work(struct work_struct*w){
 assert(!cam.lock.locked);
 w->fn(w); completed++;
}
'''+source+r'''
static struct cam_heap *one_map(void){
 struct cam_heap *h=calloc(1,sizeof(*h));
 h->map_list=calloc(1,sizeof(*h->map_list));
 h->map_list[0].buf=dma_buf_get(10);h->map_count=1;return h;
}
int main(void){
 u32 phys[32]={[1]=0x1000};
 struct cmdq_client cl={};
 struct preview_link l={.queue=&api,.client=&cl,.bases=phys};
 struct receiver r={.cam=&cam,.link=&l,.live=true,.armed=true,.execute=true};
 struct mdp_discovery m={.r=&r};
 struct mdp_file f={.m=&m,.media=true};
 struct mdp_op ops[]={{.op=0,.engine=1,.offset=0x20,.mask=U32_MAX},{.op=3,.offset=33}};
 struct mdp_submit u={};
 l.unit[1]=&cam;
 cam.lock.locked=true;module_loaded=true;
 f.codec_job=one_map();
 cam.suspend_preparing=true;
 assert(mdp_async_submit(&f,&u,ops,2,0)==-EAGAIN);
 assert(!allocated&&f.codec_job&&media_buf.refs==1);
 cam.suspend_preparing=false;
 ops[1].offset=64;
 assert(mdp_async_submit(&f,&u,ops,2,0)==-EINVAL);
 assert(!allocated&&f.codec_job&&media_buf.refs==1);
 ops[1].offset=33;
 fail_op=1;
 assert(mdp_async_submit(&f,&u,ops,2,0)==-EINVAL);
 assert(!allocated&&f.codec_job&&media_buf.refs==1);
 fail_op=0;
 assert(!mdp_async_submit(&f,&u,ops,2,0));
 assert(u.job && f.completed[0]==u.job && m.async_live==1 && allocated==1 && !submitted);
 assert(!f.codec_job&&media_buf.refs==1);
 struct mdp_wait w={.job=u.job};
 assert(!mdp_wait_done(&f,&w));
 assert(!m.async_live&&!media_buf.refs&&!allocated&&m.waits==1&&submitted==1);
 assert(mdp_wait_done(&f,&w)==-ENOENT);
 f.codec_job=one_map();
 assert(!mdp_async_submit(&f,&u,ops,2,0));
 failed=1;w.job=u.job;
 assert(mdp_wait_done(&f,&w)==-EIO);
 assert(!f.pending[0]&&!f.completed[0]&&!media_buf.refs&&!allocated);
 assert(m.aborted==1);m.aborted=0;failed=0;
 for(int i=0;i<32;i++){
  f.codec_job=one_map();
  assert(!mdp_async_submit(&f,&u,ops,2,i));
 }
 assert(m.async_live==32&&media_buf.refs==32);
 mdp_async_drain(&f);
 assert(m.async_live==0&&m.async_queued==34&&m.async_done==34&&m.async_failed==1);
 assert(!media_buf.refs&&!module_refs&&!allocated&&!transition_lock.locked&&completed==34);
 assert(cam.lock.locked);
 f.codec_job=one_map();stuck=1;
 assert(!mdp_async_submit(&f,&u,ops,2,0));
 w.job=u.job;
 assert(mdp_wait_done(&f,&w)==-EIO);
 assert(m.aborted==1&&cam.fault&&m.stalled_job&&m.stalled_codec);
 assert(m.stalled_job->maps==m.stalled_codec&&m.stalled_job->pkt&&allocated==1);
 assert(media_buf.refs==1&&!f.pending[0]&&!f.completed[0]);
 /* Simulate a reset only after proving neither object was released. */
 free_packet(m.stalled_job->pkt);
 cam_heap_unmap(m.stalled_codec);
 free(m.stalled_codec->map_list);free(m.stalled_codec);free(m.stalled_job);
 assert(!media_buf.refs&&!allocated);
 (void)checksum;(void)mdp_info_ioctl;(void)mdp_info_open;(void)mdp_info_release;
 puts("MDP GCE submission, async ownership, failures, WAIT and close drain passed");
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

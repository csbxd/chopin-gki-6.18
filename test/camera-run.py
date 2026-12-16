"""Simulate generalized MDP/DIP execution across even/odd lanes, stale events,
readback slots, POLL, WRITE_FROM_REG, and display event isolation."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
valid = runpy.run_path(str(root/'test/camera-valid.py'))
prefix = valid['code'].split('int main(void)')[0]
source = (root/'chopin/chopin-cam-run.h').read_text()
code = prefix + r'''
#define __iomem
#define readl_poll_timeout(p,v,c,delay,limit) ({(v)=readl(p);(c)?0:-ETIMEDOUT;})
struct preview_link {void *unit[MDP_UNIT_COUNT],*gce;u32 sw_gate;bool on;};
static int fault, nstart, nend;
static u32 engines[MDP_UNIT_COUNT][1024],gce[1024],events[1024],saved[1024];
static int preview_open(struct preview_link *l){assert(!l->on);l->on=true;return 0;}
static int preview_state(struct preview_link *l){assert(l->on);return nend&&fault==5?-EBUSY:0;}
static int preview_close(struct preview_link *l){assert(l->on);l->on=false;return 0;}
static u32 readl(void *p){
 if(p==gce+0x64/4)return events[gce[0x60/4]];
 return *(u32*)p;
}
static void writel(u32 value,void *p){
 if(p==gce+0x68/4){
  assert(value<512);
  if(fault!=4)events[value]=0;
  return;
 }
 if(p==engines[31]+0xe0/4){
  if(fault!=7)events[258]=1;
  if(fault!=8)events[274]=1;
  if(fault!=9)events[305]=1;
  if(fault!=10)events[289]=1;
  nstart++;nend++;
 }else if(p==engines[31]+0x20/4){
  if(fault!=1)events[272]=1;
  nstart++;
 }else if(p==engines[31]+0x40/4){
  events[273]=1;events[290]=1;
  nstart++;nend++;
 }else if(p==engines[36]){
  if(fault!=2)events[33]=1;
  if(fault!=3)events[291]=1;
  nend++;
 }else if(p==engines[32]+0x7cc/4&&value==1){
  events[54]=1;
  nend++;
 }
 *(u32*)p=value;
}
''' + source[source.index('static int preview_token('):source.index('static int preview_submit(')] + r'''
int main(void) {
 struct mdp_op ops[PV_COUNT]={};
 for(int i=0;i<PV_COUNT;i++){
  const struct preview_key *k=(i<PV_PREFIX)?&preview_keys[i]:&preview_keys[PV_PREFIX+(i-PV_PREFIX)%PV_TILE_OPS];
  ops[i].engine=k->unit;ops[i].offset=k->offset;
  if(k->action>=PV_WAIT){ops[i].op=k->action==PV_WAIT?3:5;continue;}
  ops[i].mask=k->action==PV_FULL?U32_MAX:1;ops[i].value=1;
 }
 int cases=0;
 /* 1. 421-op DIP_A + WROT0 with stale events and injected timeouts. */
 for(int stale=0;stale<8;stale++)for(fault=0;fault<7;fault++){
  if(fault==4&&!stale)continue;
  struct preview_link l={.gce=gce,.sw_gate=fault==6};
  struct mdp_discovery m={};
  struct mdp_file f={.m=&m};
  for(int i=0;i<MDP_UNIT_COUNT;i++)l.unit[i]=engines[i];
  nstart=nend=0;
  memset(events,0,sizeof(events));
  gce[0x60/4]=99;
  events[272]=!!(stale&1);events[33]=!!(stale&2);events[291]=!!(stale&4);
  events[7]=events[999]=1;memcpy(saved,events,sizeof(saved));
  int rc=preview_run(&l,&f,ops,PV_COUNT);
  assert(gce[0x60/4]==99&&events[7]==1&&events[999]==1);
  for(int i=0;i<1024;i++)if(i!=33&&i!=272&&i!=291)assert(events[i]==saved[i]);
  if(!fault){
   assert(!rc&&!l.on&&nstart==3&&nend==3&&m.presented==6&&m.executed==421&&!m.aborted);
  }else if(fault==6){
   assert(rc==-EHOSTDOWN&&!l.on&&!nstart&&!m.aborted);
  }else{
   assert(rc<0&&l.on&&m.aborted==1);
   if(fault==5)assert(m.phase==5&&rc==-EBUSY);
   else assert(m.phase==4&&rc==-ETIMEDOUT);
  }
  cases++;
 }
 /* 2. 200-op RDMA2 -> WROT2 transfer. */
 struct mdp_op copy[PV_COPY_COUNT]={};
 for(int i=0;i<PV_COPY_COUNT;i++){
  const struct preview_key *k=(i<PV_COPY_PREFIX)?&transfer_keys[i]:&transfer_keys[PV_COPY_PREFIX+(i-PV_COPY_PREFIX)%PV_COPY_TILE_OPS];
  copy[i].engine=k->unit;copy[i].offset=k->offset;
  if(k->action>=PV_WAIT){copy[i].op=k->action==PV_WAIT?3:5;continue;}
  copy[i].mask=k->action==PV_FULL?U32_MAX:1;copy[i].value=1;
 }
 for(int stale=0;stale<16;stale++)for(fault=7;fault<12;fault++){
  struct preview_link l={.gce=gce};
  struct mdp_discovery m={};
  struct mdp_file f={.m=&m};
  for(int i=0;i<MDP_UNIT_COUNT;i++)l.unit[i]=engines[i];
  nstart=nend=0;memset(events,0,sizeof(events));gce[0x60/4]=99;
  events[258]=!!(stale&1);events[274]=!!(stale&2);
  events[305]=!!(stale&4);events[289]=!!(stale&8);
  events[33]=events[291]=events[272]=1;
  int rc=preview_run(&l,&f,copy,PV_COPY_COUNT);
  assert(events[33]&&events[291]&&events[272]&&gce[0x60/4]==99);
  if(fault==11)assert(!rc&&!l.on&&m.presented==2&&m.executed==200);
  else assert(rc==-ETIMEDOUT&&l.on&&m.aborted==1&&!m.presented);
  cases++;
 }
 /* 3. Odd lane WROT1 + READ + POLL + WRITE_FROM_REG + NOP. */
 {
  struct preview_link l={.gce=gce};
  struct mdp_discovery m={};
  struct mdp_file f={.m=&m};
  u32 slot_data[4]={};
  f.slots[0]=(struct mdp_slot){.count=4,.data=slot_data};
  for(int i=0;i<MDP_UNIT_COUNT;i++)l.unit[i]=engines[i];
  fault=0;nstart=nend=0;memset(events,0,sizeof(events));gce[0x60/4]=99;
  engines[18][0x0d0/4]=0xcafebabe;
  engines[18][0x07c/4]=0;
  struct mdp_op odd[]={
   {.op=0,.engine=31,.offset=0x40,.value=1,.mask=U32_MAX},
   {.op=3,.offset=15}, /* WROT1_SOF (273) */
   {.op=3,.offset=34}, /* WROT1_EOF (290) */
   {.op=1,.engine=18,.offset=0x0d0,.value=0},
   {.op=2,.engine=18,.offset=0x07c,.value=0,.mask=1},
   {.op=9,.engine=14,.offset=0x010,.value=(18U<<16)|0x0d0},
   {.op=14},
  };
  assert(!preview_run(&l,&f,odd,ARRAY_SIZE(odd)));
  assert(!l.on&&m.presented==1&&m.executed==7&&slot_data[0]==0xcafebabe&&engines[14][0x010/4]==0xcafebabe);
  cases++;
 }
 /* 4. MSFDL: ACQUIRE(666), MSF_START (0x7cc), WAIT(91 -> HW 54), CLEAR(666). */
 {
  struct preview_link l={.gce=gce};
  struct mdp_discovery m={};
  struct mdp_file f={.m=&m};
  for(int i=0;i<MDP_UNIT_COUNT;i++)l.unit[i]=engines[i];
  fault=0;nstart=nend=0;memset(events,0,sizeof(events));gce[0x60/4]=99;
  events[54]=1;events[666]=1; /* stale HW 54 cleared; SW 666 never touched in GCE */
  struct mdp_op msfdl[]={
   {.op=7,.offset=666},
   {.op=0,.engine=32,.offset=0x7c0,.value=0x50000000,.mask=0xfffffff0U},
   {.op=0,.engine=32,.offset=0x804,.value=0x50000100,.mask=0xfffffff0U},
   {.op=0,.engine=32,.offset=0x7cc,.value=1,.mask=1},
   {.op=3,.offset=91},
   {.op=0,.engine=32,.offset=0x7c8,.value=1,.mask=1},
   {.op=5,.offset=666},
  };
  assert(!preview_run(&l,&f,msfdl,ARRAY_SIZE(msfdl)));
  assert(!l.on&&nend==1&&m.presented==1&&m.executed==7&&events[666]==1&&gce[0x60/4]==99);
  cases++;
 }
 (void)mdp_info_open;(void)mdp_info_ioctl;(void)mdp_info_release;
 (void)mdp_validate_job;(void)checksum;
 printf("%d generalized MDP/DIP execution, readback, odd-lane and fault scenarios passed\n",cases);
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

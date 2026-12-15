"""Check the actual three-tile loop against stale and missing hardware events."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
valid = runpy.run_path(str(root/'test/camera-valid.py'))
prefix = valid['code'].split('int main(void)')[0]
source = (root/'chopin/chopin-cam-run.h').read_text()
code = prefix + r'''
#define __iomem
#define readl_poll_timeout(p,v,c,delay,limit) ({(v)=readl(p);(c)?0:-ETIMEDOUT;})
struct preview_link {void *unit[38],*gce;u32 sw_gate;bool on;};
static int fault, nstart, nend;
static u32 engines[38][1024],gce[1024],events[1024],saved[1024];
static int preview_open(struct preview_link *l){assert(!l->on);l->on=true;return 0;}
static int preview_state(struct preview_link *l){assert(l->on);return nend&&fault==5?-EBUSY:0;}
static int preview_close(struct preview_link *l){assert(l->on);l->on=false;return 0;}
static u32 readl(void *p){
 if(p==gce+0x64/4)return events[gce[0x60/4]];
 return *(u32*)p;
}
static void writel(u32 value,void *p){
 if(p==gce+0x68/4){
  assert(value==272||value==33||value==291||value==258||value==274||value==305||value==289);
  if(fault!=4)events[value]=0;
  return;
 }
 if(p==engines[31]+0xe0/4){
  assert(!events[258]&&!events[274]&&!events[305]&&!events[289]);
  if(fault!=7)events[258]=1;
  if(fault!=8)events[274]=1;
  if(fault!=9)events[305]=1;
  if(fault!=10)events[289]=1;
  nstart++;nend++;
 }else if(p==engines[31]+0x20/4){
  assert(!events[272]&&!events[33]&&!events[291]);
  if(fault!=1)events[272]=1;
  nstart++;
 }else if(p==engines[36]){
  assert(nstart==nend+1&&!events[272]);
  if(fault!=2)events[33]=1;
  if(fault!=3)events[291]=1;
  nend++;
 }
 *(u32*)p=value;
}
''' + source[source.index('static int preview_token('):source.index('static int preview_submit(')] + r'''
int main(void) {
 struct mdp_op ops[PV_COUNT+PV_MAX_EXTRA]={};
 for(int i=0;i<PV_COUNT;i++){
  const struct preview_key *k=preview_key_at(i);
  ops[i].engine=k->unit;ops[i].offset=k->offset;
  ops[i].mask=k->action==PV_FULL?U32_MAX:1;ops[i].value=1;
 }
 assert(chopin_gce_data.event[14]==272&&chopin_gce_data.event[33]==291&&chopin_gce_data.event[43]==33);
 int cases=0;
 for(int stale=0;stale<8;stale++)for(fault=0;fault<7;fault++){
  if(fault==4&&!stale)continue;
  struct preview_link l={.gce=gce,.sw_gate=fault==6};
  struct mdp_discovery m={};
  for(int i=0;i<38;i++)l.unit[i]=engines[i];
  nstart=nend=0;
  memset(events,0,sizeof(events));
  gce[0x60/4]=99;
  events[272]=!!(stale&1);events[33]=!!(stale&2);events[291]=!!(stale&4);
  events[7]=events[999]=1;memcpy(saved,events,sizeof(saved));
  int rc=preview_run(&l,&m,ops,PV_COUNT);
  assert(gce[0x60/4]==99&&events[7]==1&&events[999]==1);
  for(int i=0;i<1024;i++)if(i!=33&&i!=272&&i!=291)assert(events[i]==saved[i]);
  if(!fault){
   assert(!rc&&!l.on&&nstart==3&&nend==3&&m.presented==3&&m.executed==421&&!m.aborted);
  }else if(fault==6){
   assert(rc==-EHOSTDOWN&&!l.on&&!nstart&&!m.aborted);
  }else{
   assert(rc<0&&l.on&&m.aborted==1);
   if(fault==5)assert(m.phase==5&&rc==-EBUSY);
   else assert(m.phase==4&&rc==-ETIMEDOUT&&m.presented==0);
  }
  cases++;
 }
 for(u32 extra=1;extra<=3;extra++){
  for(u32 i=0;i<PV_COUNT+extra;i++){
   const struct preview_key *k=preview_job_key(i,PV_COUNT+extra);
   assert(k);
   ops[i].engine=k->unit;ops[i].offset=k->offset;
   ops[i].mask=k->action==PV_FULL?U32_MAX:1;ops[i].value=1;
  }
  struct preview_link l={.gce=gce};
  struct mdp_discovery m={};
  for(int i=0;i<38;i++)l.unit[i]=engines[i];
  fault=0;nstart=nend=0;memset(events,0,sizeof(events));gce[0x60/4]=99;
  assert(!preview_run(&l,&m,ops,PV_COUNT+extra)&&!l.on&&nstart==3&&nend==3&&m.presented==3&&m.executed==PV_COUNT+extra&&!m.aborted);
  cases++;
 }
 {
  struct preview_link l={.gce=gce};
  struct mdp_discovery m={};
  assert(preview_run(&l,&m,ops,100)==-EINVAL);
  assert(preview_run(&l,&m,ops,PV_COUNT+PV_MAX_EXTRA+1)==-EINVAL);
  cases+=2;
 }
 for(int i=0;i<PV_COPY_COUNT;i++){
  const struct preview_key *k=transfer_key_at(i);
  ops[i].engine=k->unit;ops[i].offset=k->offset;ops[i].value=1;
  ops[i].mask=k->action==PV_FULL?U32_MAX:1;
 }
 for(int stale=0;stale<16;stale++)for(fault=7;fault<12;fault++){
  struct preview_link l={.gce=gce};
  struct mdp_discovery m={};
  for(int i=0;i<38;i++)l.unit[i]=engines[i];
  nstart=nend=0;
  memset(events,0,sizeof(events));
  gce[0x60/4]=99;
  events[258]=!!(stale&1);events[274]=!!(stale&2);
  events[305]=!!(stale&4);events[289]=!!(stale&8);
  events[33]=events[291]=events[272]=1;
  int rc=preview_run(&l,&m,ops,PV_COPY_COUNT);
  assert(events[33]&&events[291]&&events[272]&&gce[0x60/4]==99);
  if(fault==11)assert(!rc&&!l.on&&m.presented==2&&m.executed==200);
  else assert(rc==-ETIMEDOUT&&l.on&&m.aborted==1&&!m.presented);
  cases++;
 }
 (void)mdp_info_open;(void)mdp_info_ioctl;(void)mdp_info_release;
 (void)preview_validate;(void)transfer_validate;(void)checksum;
 printf("%d clock, stale event, dropped start/end and ownership scenarios passed\n",cases);
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

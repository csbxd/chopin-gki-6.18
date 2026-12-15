"""Exercise the physical RAW island routines, including both shared-bus users."""
from pathlib import Path
import runpy

path = Path(__file__).resolve()
mem = runpy.run_path(str(path.with_name('camera-memory.py')))
raw = (path.parents[1]/'chopin/chopin-cam-raw.h').read_text()
code = mem['code'].split('int main(void)')[0] + r'''
#undef writel
static int mdp_endpoint_start(struct cam_mdp *m){
 assert(m->allowed&&m->test_ok&&!m->pm_on);
 m->pm_on=true;return 0;
}
static int mdp_endpoint_stop(struct cam_mdp *m){m->pm_on=false;return 0;}
static void raw_write(u32 v,void *p);
#define writel raw_write
''' + raw[raw.index('#define RAW_MAIN_GATE'):raw.index('static void raw_drop_endpoint(')] + r'''
static struct cam_raw s;
static u32 raw_core[3][8192],raw_gate[3][3];
static int block;
static void raw_write(u32 v,void *p){
 assert(m.pm_on&&m.allowed&&r.domain_owned);
 if (p==cg+1 || p==cg+2){
  assert(!(v&~RAW_MAIN_GATE));
  if(block==2&&p==cg+2)return;
  if(block==80&&p==cg+1)return;
  if(p==cg+1)cg[0]|=v;else cg[0]&=~v;
  return;
 }
 for(int i=0;i<3;i++){
  struct isp_island *u=&s.pipe[i];
  if(p==u->pwr){
   u32 *reg=p;
   assert(!((*reg^v)&~0x11fU));
   if((v&12)==12 && s.stage!=block){
    spm[0x16c/4]|=u->bit;spm[0x170/4]|=u->bit;
   }
   // The driver advances to the final poll phase after clearing PWR_ON_2ND.
   if(!(v&12) && (s.stage<50 || s.stage+1!=block)){
    spm[0x16c/4]&=~u->bit;spm[0x170/4]&=~u->bit;
   }
   if(s.stage!=block)v=(v&~CAM_SRAM_ACK)|((v&CAM_SRAM)<<4);
   *reg=v;
   return;
  }
  if(p==u->cg+4 || p==u->cg+8){
   assert(!(v&~7U) && (r.owned_raw&u->bit));
   if(s.stage==block)return;
   if(p==u->cg+4)raw_gate[i][0]|=v;else raw_gate[i][0]&=~v;
   return;
  }
  if(v==u->first || v==u->second){
   if(p!=infra+0x2d4/4 && p!=infra+0x2d8/4)continue;
   if(s.stage==block)return;
   if(p==infra+0x2d4/4){
    infra[0x2d0/4]|=v;infra[0x2ec/4]|=v;
   }else{
    infra[0x2d0/4]&=~v;infra[0x2ec/4]&=~v;
   }
   assert(!chopin_disp_mm_blocked(infra[0x2d0/4],infra[0x2ec/4]));
   return;
  }
 }
 assert(!"unknown power or bus write");
}
static void init_raw(int gated) {
 init_mdp(63);
 block=-1;
 r.mdp=&m;
 m.test_ok=true;
 memset(raw_core,0,sizeof(raw_core));
 memset(&s,0,sizeof(s));s.r=&r;
 for(int i=0;i<3;i++){
  spm[(0x360+4*i)/4]=0x1112;
  s.pipe[i]=(struct isp_island){.pwr=spm+0x360/4+i,.cg=raw_gate[i],.core=raw_core[i],
             .bit=BIT(24+i),.first=BIT(18+i*2),.second=BIT(19+i*2)};
  raw_gate[i][0]=BIT(26)|((gated>>(3*i))&7);
 }
}
static void restored(void){
 assert(!m.allowed&&!m.pm_on&&!m.enabled&&!r.domain_owned&&!r.owned_raw);
 assert(spm[0x16c/4]==0x10580fff && spm[0x170/4]==0x10580fff);
 for(int i=0;i<3;i++)assert(spm[(0x360+4*i)/4]==0x1112);
 assert(!chopin_disp_mm_blocked(infra[0x2d0/4],infra[0x2ec/4]));
}
int main(void){
 for(int flags=0;flags<512;flags++){
  init_raw(flags);
  for(int j=1;j<=2;j++){
   assert(!raw_trial(&s));restored();
   assert(!cam.fault&&s.mask==7&&s.runs==j&&r.raw_isolation==RAW_ISOLATE);
   for(int i=0;i<3;i++)assert(raw_gate[i][0]==(BIT(26)|((flags>>(3*i))&7)));
  }
 }
 for(int k=0;k<3;k++){
  for(int warm=0;warm<2;warm++){
   for(int step=0;step<=3;step++){
    if(!warm&&step==2)continue;
    init_raw(511);if(warm)assert(!raw_trial(&s));block=10+10*k+step;
    assert(raw_trial(&s)<0);restored();
   }
   for(int kind=0;kind<4;kind++){
    const int offsets[4]={0x14,0x18,0x1f00,0x1f04};
    init_raw(511);if(warm)assert(!raw_trial(&s));
    raw_core[k][offsets[kind]/4]=1;
    assert(raw_trial(&s)==-EBUSY);restored();
   }
  }
  for(int step=0;step<4;step++){
   init_raw(511);block=50+10*k+step;
   assert(raw_trial(&s)<0&&cam.fault&&r.domain_owned);
  }
 }
 init_raw(511);block=2;assert(raw_trial(&s)<0);restored();
 init_raw(511);block=80;assert(raw_trial(&s)<0&&cam.fault&&r.domain_owned);
 printf("%d RAW gate combinations and failures, cold and warm, display check at each transition\n",tests);
}
'''
if __name__ == '__main__':
    mem['fixture']['run'](code)

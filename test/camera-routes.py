"""Inject bad LARB ports, inherited clocks, live scanout and failed power votes."""
from pathlib import Path
import runpy

api = runpy.run_path(str(Path(__file__).with_name("camera-raw.py")))
raw = api["raw"]
code = api["code"].split('int main(void)')[0] + r'''
struct device { int id; };
struct platform_device { struct device dev; };
static struct platform_device clients[4];
static u32 disp[1024], scan[2][1024], mmu0[1024], smi0[1024], larbs[4][1024];
static int err, active, checked;
static int raw_attach_one(struct cam_raw *v, unsigned int i){
 assert(v==&s && i<4 && m.allowed && m.pm_on && r.owned_raw==CAM_RAW);
 assert((int)i==active);
 if(err==10+i)return -ENODEV;
 if(i==2){
  for(int j=DISP_INFRA;j<=DISP_MMU;j++)
   assert(!cam_gate_prepare(&m.gates[j].hw) && m.gates[j].voting);
  mmu0[0]=(err==21)?0x200:mmu[0];
  mmu0[0x124/4]=(err==22)?0:0x3fff;
  if(err==23)scan[1][0x398/4]=1;
  if(err==24)smi0[0x220/4]=0x4514;
 }
 for(int j=RAW_A_APB+2*i;j<=RAW_A_SMI+2*i;j++)assert(!cam_gate_prepare(&m.gates[j].hw));
 s.route[i]=&clients[i];clients[i].dev.id=i;
 s.endpoints|=BIT(i);active++;
 return 0;
}
static int pm_runtime_put_sync_suspend(struct device *d){
 int i=d->id;
 assert(active>0 && --active==i && (s.endpoints&BIT(i)));
 for(int j=RAW_A_SMI+2*i;j>=RAW_A_APB+2*i;j--)cam_gate_unprepare(&m.gates[j].hw);
 if(i==2)
  for(int j=DISP_MMU;j>=DISP_INFRA;j--)cam_gate_unprepare(&m.gates[j].hw);
 if(err==31 && i==2)m.gates[RAW_B_APB].voting=true;
 return err==30+i*10 ? -EBUSY : 0;
}
static int mdp_test_for(struct cam_mdp *p,struct device *d){
 assert(p==&m && d->id==checked && checked<4 && active==checked+1);
 checked++;
 return err==15+d->id?-EXDEV:0;
}
''' + raw[raw.index('static int raw_routes_put('):raw.index('static int raw_setup(')] + r'''
static void init(int failure){
 init_raw(511);top[8]|=8;
 assert(!raw_trial(&s));restored();
 s.qualified=true;
 active=checked=0;err=failure;
 spm[0x350/4]=0xd;
 m.display=disp;s.panel[0]=scan[0];s.panel[1]=scan[1];
 memset(disp,0,sizeof(disp));memset(scan,0,sizeof(scan));
 memset(smi0,0,sizeof(smi0));memset(mmu0,0,sizeof(mmu0));
 s.smi0=smi0;s.m4u0=mmu0;mmu[0]=0x100;
 for(int i=0;i<9;i++)arb[0x380/4+i]=0xaa01;
 for(int i=0;i<4;i++){
  s.larb[i]=larbs[i];
  for(int j=0;j<(i==3?4:17);j++)larbs[i][0x380/4+j]=0xaa01;
 }
 for(int i=RAW_A_APB;i<K10A_MDP_CLOCKS;i++){
  struct cam_gate *g=m.gates+i;
  g->mdp=&m;g->index=i;
  g->reg=i>=CAM14_APB?cg:raw_gate[i>=RAW_B_APB?1:i>=RAW_C_APB?2:0];
  g->mask=i==CAM14_SMI?BIT(2):0;
 }
}
static void rejected(void){
 assert(raw_route_trial(&s)<0);
 assert(!active&&!s.endpoints);
 if(err>=30)assert(cam.fault&&m.pm_on&&r.domain_owned);
 else {restored();assert(!cam.fault);}
}
int main(void){
 init(0);
 for(int n=0;n<2;n++){
  checked=0;assert(!raw_route_trial(&s));restored();
  assert(!cam.fault&&s.port_count==64&&checked==4&&!active&&!s.endpoints);
  assert(s.shared_table&&s.display_direct&&s.route_stage==50&&cg[0]==0x3ffff);
 }
 assert(raw_session_start(&s,false)==-EHOSTDOWN);
 s.routes_ok=true;
 for(int n=0;n<2;n++){
  checked=0;
  assert(!raw_session_start(&s,false)&&!checked&&s.endpoints==15);
  assert(m.allowed&&m.pm_on&&active==4&&s.display_direct);
  assert(!raw_session_stop(&s)&&!active&&!s.endpoints);restored();
 }
 for(int i=0;i<64;i++){
  init(0);
  if(i<9)arb[0x380/4+i]=1;
  else larbs[(i-9)/17][0x380/4+(i-9)%17]=1;
  rejected();
 }
 for(int i=0;i<4;i++){
  init(10+i);rejected();
  init(15+i);rejected();
  init(30+10*i);rejected();
  init(0);disp[0x110/4]=BIT(19+4*i);rejected();
 }
 for(int i=21;i<=24;i++){init(i);rejected();}
 init(31);rejected();
 init(0);top[8]^=1;rejected();
 init(0);spm[0x350/4]=0x1112;rejected();
 init(0);scan[0][0x398/4]=1;rejected();
 init(0);mmu0[0]=0x300;rejected();
 init(0);mmu0[0x124/4]=1;rejected();
 init(0);smi0[0x220/4]=0x4514;rejected();
 printf("%d cross-controller route tests with 64 ports and both live display readers\n",tests);
}
'''
if __name__ == '__main__':
    api["mem"]["fixture"]["run"](code)

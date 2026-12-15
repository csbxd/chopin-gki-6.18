"""Check cold/warm image rail sequencing and the live panel throughout."""
from pathlib import Path
import runpy

here=Path(__file__).resolve()
api=runpy.run_path(str(here.with_name('camera-routes.py')))
img=(here.parents[1]/"chopin/chopin-cam-image.h").read_text()
shared=api['code'].split('int main(void)')[0]
# The image blocks reuse raw_update() and raw_clk() from the RAW power path.
shared=shared.replace('static void raw_write(u32 v,void *p);',
                      'static void write_image(u32,void *); static void raw_write(u32 v,void *p);')
shared=shared.replace('assert(!"unknown power or bus write");','write_image(v,p);')
for sep in (',',', '):
    shared=shared.replace(f'chopin_disp_mm_blocked(infra[0x2d0/4]{sep}infra[0x2ec/4])',
                          'chopin_disp_ipe_blocked(infra[0x2d0/4],infra[0x2ec/4],'
                          'infra[0xdc8/4],spm[0x330/4],spm[0x334/4])')
code=shared+r'''
#undef writel
static void write_image(u32 val,void *p);
#define writel write_image
''' + img[img.index('#define IMAGE_DOMAINS'):img.index('static int image_attach(')] + r'''
static u32 image_cg[3][3],engine[3][2048];
static struct image_bus b;
static int stall;
static void display_ok(void){
 assert(!chopin_disp_ipe_blocked(infra[0x2d0/4],infra[0x2ec/4],
                                infra[0xdc8/4],spm[0x330/4],spm[0x334/4]));
}
static void write_image(u32 val,void *addr){
 display_ok();assert(active==4&&m.pm_on&&m.allowed);
 for(int i=0;i<3;i++){
  struct isp_island *p=b.unit+i;
  if(addr==p->pwr){
   u32 *word=addr;
   if((val&12)==12 && b.stage!=stall){
    spm[0x16c/4]|=p->bit;spm[0x170/4]|=p->bit;
   }
   if(!(val&12)&&(b.stage<60||b.stage+1!=stall)){
    spm[0x16c/4]&=~p->bit;spm[0x170/4]&=~p->bit;
    image_cg[i][0]=0xff;
   }
   if(stall!=b.stage)val=(val&~CAM_SRAM_ACK)|((val&CAM_SRAM)<<4);
   *word=val;
   display_ok();return;
  }
  if(addr==p->cg+4||addr==p->cg+8){
   u32 allow=i==2?IPE_GATES:IMAGE_GATES;
   u32 keep=i==2?(BIT(1)|BIT(2)):1;
   assert(!(val&~allow) && (r.owned_img&p->bit));
   if(stall==b.stage)return;
   if(addr==p->cg+4){assert(!(val&keep));image_cg[i][0]|=val;}
   else image_cg[i][0]&=~val;
   return;
  }
  u32 *reg=infra+(i?0x2d0:0xdc8)/4;
  u32 *ack=infra+(i?0x2ec:0xdd8)/4;
  if(addr!=reg+1 && addr!=reg+2)continue;
  if(val!=p->first&&val!=p->second)continue;
  if(stall==b.stage)return;
  if(addr==reg+1){
   u32 keep=i==2?(BIT(1)|BIT(2)):1;
   *reg|=val;
   /* Replay the stuck MM2/MM acknowledgement when SMI/LARB gate is closed. */
   if(b.last_clock[i] && (image_cg[i][0]&keep) && stall<0)return;
   *ack|=val;
  }
  else {*reg&=~val;*ack&=~val;}
  display_ok();return;
 }
 assert(!"unknown image write");
}
static void begin_trial(void){
 init(0);(void)rejected;r.raw=&s;
 top[8]|=0x01010000;
 top[12]|=0x01;
 assert(!raw_route_trial(&s));s.routes_ok=true;
 assert(!raw_session_start(&s,false));
 memset(&b,0,sizeof(b));b.r=&r;r.images=&b;stall=-1;
 memset(engine,0,sizeof(engine));
 for(int i=0;i<3;i++){
  spm[0x330/4+i]=0x1112;
  image_cg[i][0]=0xff;
  b.unit[i]=(struct isp_island){
   .pwr=spm+0x330/4+i,.bit=BIT(12+i),.cg=image_cg[i],.core=engine[i],
   .first=BIT(i==2?16:i?14:8),.second=BIT(i==2?17:i?15:9)
  };
  m.image_cg[i]=image_cg[i];
  for(int j=0;j<2;j++){
   int n=IMG1_APB+i*2+j;
   m.gates[n]=(struct cam_gate){.mdp=&m,.index=n};
  }
 }
}
static void end_trial(void){
 display_ok();
 assert(!r.owned_img&&!b.active&&display_bus_ready(&m)&&!cam.fault);
 for(int i=0;i<3;i++)assert(spm[0x330/4+i]==0x1112&&image_cg[i][0]==0xff);
 assert(!raw_session_stop(&s));restored();
}
int main(void){
 begin_trial();
 for(int i=0;i<4;i++){
  assert(!image_pair_up(&b)&&r.owned_img==0x7000&&b.active==7);
  assert(!r.image_isolation[0]&&!r.image_isolation[1]&&!r.image_isolation[2]);
  for(int n=IMG1_APB;n<K10A_CAMERA_CLOCKS;n++){
   assert(!cam_gate_prepare(&m.gates[n].hw)&&m.gates[n].voting);
   cam_gate_unprepare(&m.gates[n].hw);assert(!m.gates[n].voting);
  }
  assert(!image_pair_down(&b)&&!r.owned_img&&!b.active);
  assert(r.image_isolation[0]==0x300&&r.image_isolation[1]==0xc000&&r.image_isolation[2]==0x30000);
 }
 end_trial();
 for(int i=0;i<3;i++){
  for(int warm=0;warm<2;warm++){
   for(int j=0;j<4;j++){
    if(j==2&&!warm)continue;
    begin_trial();
    if(warm)assert(!image_pair_up(&b)&&!image_pair_down(&b));
    stall=10+i*10+j;
    assert(image_pair_up(&b)<0);end_trial();
   }
  }
  for(int j=0;j<4;j++){
   begin_trial();assert(!image_pair_up(&b));stall=60+i*10+j;
   assert(image_pair_down(&b)<0&&cam.fault&&r.owned_img);
  }
 }
 begin_trial();top[8]^=BIT(16);assert(image_pair_up(&b)<0);end_trial();
 begin_trial();top[8]^=BIT(31);assert(image_pair_up(&b)<0);end_trial();
 begin_trial();top[12]^=BIT(7);assert(image_pair_up(&b)<0);end_trial();
 begin_trial();top[12]=(top[12]&~0xfU)|9;assert(image_pair_up(&b)<0);end_trial();
 begin_trial();assert(!image_pair_up(&b));engine[0][0x1000/4]=1;
 assert(image_pair_down(&b)==-EBUSY&&cam.fault&&r.owned_img==0x7000);
 begin_trial();assert(!image_pair_up(&b));engine[2][0x04/4]=1;
 assert(image_pair_down(&b)==-EBUSY&&cam.fault&&r.owned_img==0x7000);
 begin_trial();assert(!image_pair_up(&b));image_cg[0][0]|=1;
 assert(image_pair_down(&b)==-ETIMEDOUT&&b.stage==61&&r.image_isolation[0]==0x100);
 begin_trial();assert(!image_pair_up(&b));image_cg[2][0]|=BIT(1);
 assert(image_pair_down(&b)==-ETIMEDOUT&&b.stage==81&&r.image_isolation[2]==0x10000);
 printf("%d three-block image+IPE handoff cases including rollback and shared display isolation\n",tests);
}
'''
api['api']['mem']['fixture']['run'](code)

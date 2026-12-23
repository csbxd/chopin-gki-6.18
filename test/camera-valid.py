"""Generalized MDP/DIP validator: accept safe multi-lane camera jobs and reject
every register, event, engine, readback and DMA-BUF boundary violation."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
api = runpy.run_path(str(root/'test/camera-mdp.py'))
prefix = api['code'].split('int main(void)')[0]
checks = api['valid'].replace(api['registers'], '')
order = (root/'chopin/chopin-cam-order.h').read_text()
code = prefix + r'''
#define BUILD_BUG_ON(c) _Static_assert(!(c),"shape")
#define pr_warn_ratelimited(...) ((void)0)
''' + order + checks + r'''
int main(void){
 struct cam_iova_item maps[2]={};
 struct cam_heap h={.map_count=2,.map_list=maps};
 struct dma_buf buf={.size=640*720}, big={.size=4624*3472*3/2};
 h.map_list[0].buf=&buf;h.map_list[0].map.start=0x250000000ULL;
 h.map_list[1].buf=&big;h.map_list[1].map.start=0x260000000ULL;
 struct receiver r={.heap=&h};
 struct mdp_discovery m={.r=&r};
 struct mdp_file f={.m=&m};
 u32 slot_data[16]={};
 f.slots[0]=(struct mdp_slot){.count=16,.data=slot_data};
 u32 stop=0;

 /* Display RDMA0 and RDMA2 consume Y and C compression metadata.
  * The command validator sees only the resolved full-width address. */
 for (int engine=1; engine<=4; ++engine) {
  for (int reg=0xf20; reg<=0xf28; reg+=8) {
   assert(mdp_is_dma_addr_reg(engine,reg));
   struct mdp_submit single={.count=1};
   struct mdp_op meta={.engine=engine,.offset=reg,.value=0x50000000+640*720-4,.mask=U32_MAX};
   assert(!mdp_validate_job(&f,&single,&meta,&stop));
   meta.value++;
   assert(mdp_validate_job(&f,&single,&meta,&stop)==-ERANGE&&stop==1);
   meta.value=0x50000000;meta.mask=0xffff;
   assert(mdp_validate_job(&f,&single,&meta,&stop)==-ERANGE);
   meta.mask=U32_MAX;h.map_list[0].region=7;
   assert(mdp_validate_job(&f,&single,&meta,&stop)==-ERANGE);
   h.map_list[0].region=0;
   meta.op=9;
   assert(mdp_validate_job(&f,&single,&meta,&stop)==-EPROTO);
  }
  assert(!mdp_is_dma_addr_reg(engine,0xf24));
 }
 /* 1. Existing 421-op DIP_A + WROT0 preview recipe passes. */
 struct mdp_submit job={.count=PV_COUNT,.flags=0x11110440110ULL};
 struct mdp_op items[PV_COUNT]={};
 for(int i=0;i<PV_COUNT;i++){
  const struct preview_key *k=(i<PV_PREFIX)?&preview_keys[i]:&preview_keys[PV_PREFIX+(i-PV_PREFIX)%PV_TILE_OPS];
  struct mdp_op *p=&items[i];
  p->engine=k->unit;p->offset=k->offset;
  if(k->action>=PV_WAIT){p->op=k->action==PV_WAIT?3:5;continue;}
  p->mask=k->action==PV_FULL?UINT32_MAX:k->action==PV_BIT?1:0xfe;
  if(p->engine==PV_MSFDL||(p->engine==PV_MUTEX0&&p->offset==0x20)||
    (p->engine==PV_DIP1&&!p->offset))p->value=1;
  if(p->engine==PV_DIP0&&p->offset==4)p->value=0x50000000;
  if(p->engine==PV_DIP1&&p->offset==0x208)p->value=0x50000000;
  if(p->engine==PV_WROT0){
   if(p->offset==0xf00)p->value=0x50000000;
   if(p->offset==0xf04)p->value=0x50000000+640*480;
   if(p->offset==0x000)p->value=12;
   if(p->offset==0x030||p->offset==0x03c)p->value=640;
   if(p->offset==0x024)p->value=(480U<<16)|200U;
  }
 }
 assert(!mdp_validate_job(&f,&job,items,&stop)&&!stop);

 /* 2. Existing 200-op RDMA2 -> WROT2 transfer recipe passes. */
 struct mdp_op copy[PV_COPY_COUNT]={};
 job=(struct mdp_submit){.count=PV_COPY_COUNT,.flags=0x44444004000ULL};
 for(int i=0;i<PV_COPY_COUNT;i++){
  const struct preview_key *k=(i<PV_COPY_PREFIX)?&transfer_keys[i]:&transfer_keys[PV_COPY_PREFIX+(i-PV_COPY_PREFIX)%PV_COPY_TILE_OPS];
  struct mdp_op *p=&copy[i];
  p->engine=k->unit;p->offset=k->offset;
  if(k->action>=PV_WAIT){p->op=k->action==PV_WAIT?3:5;continue;}
  p->mask=k->action==PV_FULL?UINT32_MAX:k->action==PV_BIT?1:0x0000ffff;
  if(p->engine==PV_RDMA2){
   if(k->offset==0xf00)p->value=0x50000000;
   if(k->offset==0xf08||k->offset==0x100)p->value=0x50000000+640*480;
   if(k->offset==0x108)p->value=0x50000000+640*720;
  }else if(p->engine==PV_WROT2){
   if(k->offset==0xf00)p->value=0x60000000;
   if(k->offset==0xf04)p->value=0x60000000+640*480;
   if(k->offset==0x030||k->offset==0x03c)p->value=640;
   if(k->offset==0x024)p->value=(480U<<16)|320U;
   if(k->offset==0x000)p->value=12;
  }else if(p->engine==PV_MUTEX0&&k->offset==0xe0)p->value=1;
 }
 assert(!mdp_validate_job(&f,&job,copy,&stop)&&!stop);

 /* 3. Full-res 4624x3472 odd lane (RDMA1 -> WROT1 + DIP_B + READ/POLL/NOP). */
 struct mdp_op gen[]={
  {.op=0,.engine=40,.offset=0x220,.value=0x60000000,.mask=U32_MAX}, /* DIP_B1 CQ_THR1 */
  {.op=0,.engine=39,.offset=0x004,.value=0x60000000,.mask=U32_MAX}, /* DIP_B0 TDRI */
  {.op=0,.engine=39,.offset=0x200,.value=0x60000000,.mask=U32_MAX}, /* DIP_B0 IMGI */
  {.op=0,.engine=41,.offset=0xae8,.value=0x60000000,.mask=U32_MAX}, /* DIP_B7 UFBC */
  {.op=0,.engine=2,.offset=0xf00,.value=0x60000000,.mask=U32_MAX},  /* RDMA1 Y */
  {.op=0,.engine=2,.offset=0x100,.value=0x60000000+4624*3472,.mask=U32_MAX},
  {.op=0,.engine=2,.offset=0x000,.value=1,.mask=1},                 /* RDMA1 EN */
  {.op=0,.engine=18,.offset=0xf00,.value=0x60000000,.mask=U32_MAX}, /* WROT1 Y */
  {.op=0,.engine=18,.offset=0xf04,.value=0x60000000+4624*3472,.mask=U32_MAX},
  {.op=0,.engine=18,.offset=0x000,.value=12,.mask=U32_MAX},
  {.op=0,.engine=18,.offset=0x030,.value=4624,.mask=U32_MAX},
  {.op=0,.engine=18,.offset=0x03c,.value=4624,.mask=U32_MAX},
  {.op=0,.engine=18,.offset=0x024,.value=(3472U<<16)|4624U,.mask=U32_MAX},
  {.op=0,.engine=18,.offset=0x07c,.value=1,.mask=1},                /* WROT1 EN */
  {.op=0,.engine=40,.offset=0x000,.value=2,.mask=2},                /* DIP_B1 START THR1 */
  {.op=5,.offset=15},                                               /* CLEAR WROT1_SOF */
  {.op=3,.offset=15},                                               /* WAIT WROT1_SOF */
  {.op=3,.offset=34},                                               /* WAIT WROT1_EOF */
  {.op=1,.engine=18,.offset=0x0d0,.value=0},                        /* READ -> slot 0 word 0 */
  {.op=2,.engine=18,.offset=0x07c,.value=0,.mask=1},                /* POLL */
  {.op=9,.engine=14,.offset=0x010,.value=(18U<<16)|0x0d0},          /* WRITE_FROM_REG */
  {.op=14},                                                         /* NOP */
 };
 job=(struct mdp_submit){.count=ARRAY_SIZE(gen),.flags=(1ULL<<13)|(1ULL<<41)|(1ULL<<61)};
 assert(!mdp_validate_job(&f,&job,gen,&stop)&&!stop);

 /* 4. Negative security checks: every forbidden write/event/address must fail. */
 /* 4a. MMSYS CG and SW reset writes must be blocked. */
 struct mdp_op bad_cg={.op=0,.engine=0,.offset=0x108,.value=1,.mask=U32_MAX};
 job=(struct mdp_submit){.count=1,.flags=1ULL<<40};
 assert(mdp_validate_job(&f,&job,&bad_cg,&stop)==-EPROTO&&stop==1);
 bad_cg.offset=0x700;
 assert(mdp_validate_job(&f,&job,&bad_cg,&stop)==-EPROTO);
 /* 4b. IMG1/IMG2 CG writes (< 0x40) must be blocked. */
 struct mdp_op bad_img={.op=0,.engine=34,.offset=0x004,.value=1,.mask=U32_MAX};
 assert(mdp_validate_job(&f,&job,&bad_img,&stop)==-EPROTO);
 bad_img.engine=38;
 assert(mdp_validate_job(&f,&job,&bad_img,&stop)==-EPROTO);
 /* 4c. Display GCE events (18, 37, 38, 39) must be blocked. */
 int disp_ev[]={18,37,38,39};
 for(int i=0;i<4;i++){
  struct mdp_op bad_ev={.op=3,.offset=disp_ev[i]};
  assert(mdp_validate_job(&f,&job,&bad_ev,&stop)==-EPROTO);
 }
 /* 4d. WROT/RDMA/DIP trigger without valid DMA-BUF must be rejected. */
 struct mdp_op no_base_wrot={.op=0,.engine=17,.offset=0x07c,.value=1,.mask=1};
 assert(mdp_validate_job(&f,&job,&no_base_wrot,&stop)==-ERANGE);
 struct mdp_op no_base_rdma={.op=0,.engine=1,.offset=0x000,.value=1,.mask=1};
 assert(mdp_validate_job(&f,&job,&no_base_rdma,&stop)==-ERANGE);
 struct mdp_op no_base_dip={.op=0,.engine=36,.offset=0x000,.value=1,.mask=1};
 assert(mdp_validate_job(&f,&job,&no_base_dip,&stop)==-ERANGE);
 /* 4e. Out-of-bounds WROT / RDMA / firmware IOVA must be rejected. */
 struct mdp_op oob_wrot[]={
  {.op=0,.engine=17,.offset=0xf00,.value=0x50000000,.mask=U32_MAX},
  {.op=0,.engine=17,.offset=0x000,.value=12,.mask=U32_MAX},
  {.op=0,.engine=17,.offset=0x030,.value=640,.mask=U32_MAX},
  {.op=0,.engine=17,.offset=0x024,.value=(481U<<16)|640U,.mask=U32_MAX},
  {.op=0,.engine=17,.offset=0x02c,.value=640*240,.mask=U32_MAX},
  {.op=0,.engine=17,.offset=0x07c,.value=1,.mask=1},
 };
 job=(struct mdp_submit){.count=ARRAY_SIZE(oob_wrot),.flags=1ULL<<40};
 assert(mdp_validate_job(&f,&job,oob_wrot,&stop)==-ERANGE&&stop==6);
 /* Firmware region must be rejected. */
 h.map_list[0].region=8;
 job=(struct mdp_submit){.count=1,.flags=1ULL<<40};
 struct mdp_op fw_addr={.op=0,.engine=17,.offset=0xf00,.value=0x50000000,.mask=U32_MAX};
 assert(mdp_validate_job(&f,&job,&fw_addr,&stop)==-ERANGE);
 h.map_list[0].region=0;
 /* 4f. WRITE_FROM_REG targeting a DMA address register must be blocked. */
 struct mdp_op bad_wfr={.op=9,.engine=17,.offset=0xf00,.value=(18U<<16)|0x0d0};
 assert(mdp_validate_job(&f,&job,&bad_wfr,&stop)==-EPROTO);
 /* 4g. Disallowed engine flags (WPE/RSC/FDVT) and secure=1 must be rejected. */
 job=(struct mdp_submit){.count=1,.flags=1ULL<<0};
 struct mdp_op nop={.op=14};
 assert(mdp_validate_job(&f,&job,&nop,&stop)==-EOPNOTSUPP);
 job=(struct mdp_submit){.count=1,.flags=1ULL<<40,.secure=1};
 assert(mdp_validate_job(&f,&job,&nop,&stop)==-EOPNOTSUPP);
 /* 4h. Invalid readback slot must be rejected. */
 job=(struct mdp_submit){.count=1,.flags=1ULL<<40};
 struct mdp_op bad_rd={.op=1,.engine=17,.offset=0x0d0,.value=0x00010000};
 assert(mdp_validate_job(&f,&job,&bad_rd,&stop)==-EINVAL);

 /* 5. MSFDL (eng 32) & MSSDL (eng 33) direct-link validation + security checks. */
 struct mdp_op msfdl[]={
  {.op=7,.offset=666},                                               /* ACQUIRE MSF */
  {.op=0,.engine=32,.offset=0x900,.value=0,.mask=U32_MAX},           /* unused DMA = 0 */
  {.op=0,.engine=32,.offset=0xa00,.value=0x50000000,.mask=U32_MAX},  /* active DMA base */
  {.op=0,.engine=32,.offset=0x7c0,.value=0x50000000,.mask=0xfffffff0U}, /* CQ base */
  {.op=0,.engine=32,.offset=0x804,.value=0x50000100,.mask=0xfffffff0U}, /* TDRI base */
  {.op=0,.engine=32,.offset=0x7cc,.value=1,.mask=1},                 /* MSF start */
  {.op=3,.offset=91},                                                /* WAIT MSF_EOF (54) */
  {.op=0,.engine=32,.offset=0x7c8,.value=1,.mask=1},                 /* MSF W1C */
  {.op=5,.offset=666},                                               /* CLEAR MSF */
  {.op=7,.offset=665},                                               /* ACQUIRE MSS */
  {.op=0,.engine=33,.offset=0x500,.value=0x50000000,.mask=U32_MAX},  /* MSS CQ base */
  {.op=0,.engine=33,.offset=0x804,.value=0x50000200,.mask=U32_MAX},  /* MSS TDRI base */
  {.op=0,.engine=33,.offset=0x50c,.value=1,.mask=1},                 /* MSS start */
  {.op=5,.offset=665},                                               /* CLEAR MSS */
 };
 job=(struct mdp_submit){.count=ARRAY_SIZE(msfdl),.flags=0x11110440110ULL};
 assert(!mdp_validate_job(&f,&job,msfdl,&stop)&&!stop);

 /* 5a. MSF/MSS start without valid CQ base must fail. */
 struct mdp_op no_msf_cq={.op=0,.engine=32,.offset=0x7cc,.value=1,.mask=1};
 job=(struct mdp_submit){.count=1,.flags=1ULL<<40};
 assert(mdp_validate_job(&f,&job,&no_msf_cq,&stop)==-ERANGE);
 struct mdp_op no_mss_cq={.op=0,.engine=33,.offset=0x50c,.value=1,.mask=1};
 assert(mdp_validate_job(&f,&job,&no_mss_cq,&stop)==-ERANGE);
 /* 5b. Partial mask hiding high address bits on MSF 0x7c0/0x804/0xa00 must fail. */
 struct mdp_op bad_msf_mask={.op=0,.engine=32,.offset=0x7c0,.value=0x50000000,.mask=0x0ffffff0U};
 assert(mdp_validate_job(&f,&job,&bad_msf_mask,&stop)==-ERANGE);
 struct mdp_op bad_msf_dma={.op=0,.engine=32,.offset=0xa00,.value=0xdead0000,.mask=U32_MAX};
 assert(mdp_validate_job(&f,&job,&bad_msf_dma,&stop)==-ERANGE);
 struct mdp_op bad_msf_wfr={.op=9,.engine=32,.offset=0xa00,.value=(18U<<16)|0x0d0};
 assert(mdp_validate_job(&f,&job,&bad_msf_wfr,&stop)==-EPROTO);
 /* 5c. Disallowed sync tokens (VENC 645, USER 649, display 18) must fail. */
 int bad_toks[]={18,645,649,700};
 for(int i=0;i<4;i++){
  struct mdp_op bad_acq={.op=7,.offset=bad_toks[i]};
  assert(mdp_validate_job(&f,&job,&bad_acq,&stop)==-EPROTO);
  struct mdp_op bad_clr={.op=5,.offset=bad_toks[i]};
  assert(mdp_validate_job(&f,&job,&bad_clr,&stop)==-EPROTO);
 }

 (void)mdp_info_open;(void)mdp_info_ioctl;(void)mdp_info_release;(void)checksum;
 puts("Generalized MDP/DIP validation: even/odd lanes, DIP_A/B, MSFDL/MSSDL, readback and all security guards passed");
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

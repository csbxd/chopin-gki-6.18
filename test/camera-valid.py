"""The fixed preview recipe must fail closed if any step or range changes."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
api = runpy.run_path(str(root/'test/camera-mdp.py'))
prefix = api['code'].split('int main(void)')[0]
checks = (root/'chopin/chopin-cam-valid.h').read_text().replace(
    '#include "chopin-cam-order.h"', (root/'chopin/chopin-cam-order.h').read_text())
code = prefix + r'''
#define BUILD_BUG_ON(c) _Static_assert(!(c),"shape")
''' + checks + r'''
int main(void){
 struct cam_heap h={.map_count=1};
 struct dma_buf buf={.size=640*720};
 h.map_list[0].buf=&buf;h.map_list[0].map.start=0x250000000ULL;
 struct mdp_submit job={.count=PV_COUNT,.flags=PREVIEW_ENGINES};
 struct mdp_op items[PV_COUNT]={};
 struct preview_bounds b={.format=12,.w={266,262,112},.stride=640,.c_stride=640,
                          .tiles=3,.layout=7,.checked=7,.last=640,.cq=1};
 u32 stop;
 assert(!preview_key_at(PV_COUNT)&&PV_COUNT==421);
 assert(!transfer_key_at(PV_COPY_COUNT)&&PV_COPY_COUNT==200);
 for(int i=0;i<PV_COUNT;i++){
  const struct preview_key *k=preview_key_at(i);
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
   if(p->offset==0x30||p->offset==0x3c)p->value=640;
  }
 }
 assert(!preview_validate(&h,&job,items,&b,&stop)&&!stop);
 struct mdp_op follow[PV_COUNT+PV_MAX_EXTRA];
 for(u32 extra=1;extra<=PV_MAX_EXTRA;extra++){
  memcpy(follow,items,PV_PREFIX*sizeof(items[0]));
  for(u32 e=0;e<extra;e++)follow[PV_PREFIX+e]=items[44];
  memcpy(follow+PV_PREFIX+extra,items+PV_PREFIX,(PV_COUNT-PV_PREFIX)*sizeof(items[0]));
  job.count=PV_COUNT+extra;
  assert(!preview_validate(&h,&job,follow,&b,&stop)&&!stop);
 }
 follow[PV_PREFIX+1].engine=3;
 job.count=PV_COUNT+2;
 assert(preview_validate(&h,&job,follow,&b,&stop)==-EPROTO&&stop==PV_PREFIX+2);
 job.count=PV_COUNT+PV_MAX_EXTRA+1;
 assert(preview_validate(&h,&job,follow,&b,&stop)==-EOPNOTSUPP);
 job.count=PV_COUNT;
 for(int j=0;j<PV_COUNT;j++){
  struct mdp_op saved=items[j];
  items[j].offset^=4;assert(preview_validate(&h,&job,items,&b,&stop)==-EPROTO&&stop==j+1);
  items[j]=saved;items[j].op=13;assert(preview_validate(&h,&job,items,&b,&stop)==-EPROTO);
  items[j]=saved;
  if(!saved.op){
   items[j].engine=63;assert(preview_validate(&h,&job,items,&b,&stop)==-EPROTO);
   items[j]=saved;items[j].mask=0;assert(preview_validate(&h,&job,items,&b,&stop)==-EPROTO);
  }
  items[j]=saved;
 }
 buf.size--;assert(preview_validate(&h,&job,items,&b,&stop)==-ERANGE);buf.size++;
 h.map_list[0].region=8;assert(preview_validate(&h,&job,items,&b,&stop)==-ERANGE);h.map_list[0].region=0;
 b.checked=3;assert(preview_validate(&h,&job,items,&b,&stop)==-ERANGE);b.checked=7;
 b.cq=0;assert(preview_validate(&h,&job,items,&b,&stop)==-ERANGE);b.cq=1;
 job.secure=1;assert(preview_validate(&h,&job,items,&b,&stop)==-EOPNOTSUPP);
 h.map_count=2;h.map_list[1].buf=&buf;h.map_list[1].map.start=0x260000000ULL;
 struct receiver r={.heap=&h};struct mdp_discovery m={.r=&r};
 struct mdp_file f={.m=&m};
 struct mdp_op copy[PV_COPY_COUNT]={};
 struct preview_scan scan={};
 job=(struct mdp_submit){.count=PV_COPY_COUNT,.flags=TRANSFER_ENGINES};
 for(int i=0;i<PV_COPY_COUNT;i++){
  const struct preview_key *k=transfer_key_at(i);
  struct mdp_op *p=&copy[i];
  p->engine=k->unit;p->offset=k->offset;
  if(k->action>=PV_WAIT){p->op=k->action==PV_WAIT?3:5;continue;}
  p->mask=k->action==PV_FULL?UINT32_MAX:k->action==PV_BIT?1:0x0000ffff;
  bool second=i>=PV_COPY_PREFIX+PV_COPY_TILE_OPS;
  if(p->engine==PV_RDMA2){
   if(k->offset==0x30)p->value=12;
   if(k->offset==0xf00)p->value=0x50000000;
   if(k->offset==0xf08||k->offset==0x100)p->value=0x50000000+640*480;
   if(k->offset==0x108)p->value=0x50000000+640*720;
   if(k->offset==0x60||k->offset==0x90)p->value=640;
   if(k->offset==0x118||k->offset==0x120)p->value=second?512:0;
   if(k->offset==0x70)p->value=480U<<16|(second?128:536);
  }else if(p->engine==PV_WROT2){
   if(k->offset==0xf00)p->value=0x60000000;
   if(k->offset==0xf04)p->value=0x60000000+640*480;
   if(k->offset==0x30||k->offset==0x3c)p->value=640;
   if(k->offset==0x2c||k->offset==0x38)p->value=second?524:0;
   if(k->offset==0x24)p->value=480U<<16|(second?116:524);
   if(k->offset==0x7c&&k->action==PV_BIT&&i%54==107%54)p->value=1;
   if(!k->offset)p->value=12;
  }else if(p->engine==PV_MUTEX0&&k->offset==0xe0)p->value=1;
  preview_measure(&h,&scan,p);
 }
 m.bounds=scan.b;preview_source(&f,&m.input,copy,PV_COPY_COUNT);
 assert(m.input.span[0]==640*480&&m.input.span[1]==640*240&&m.input.count==2);
 assert(transfer_validate(&f,&job,copy,&stop)==-ENOENT);
 f.produced[4]=0x50000000;
 assert(!transfer_validate(&f,&job,copy,&stop)&&!stop);
 for(int i=0;i<PV_COPY_COUNT;i++){
  copy[i].offset^=4;
  assert(transfer_validate(&f,&job,copy,&stop)==-EPROTO&&stop==i+1);
  copy[i].offset^=4;
 }
 copy[51].value++;assert(transfer_validate(&f,&job,copy,&stop)==-ERANGE);copy[51].value--;
 copy[72].value=copy[47].value;copy[73].value=copy[48].value;
 assert(transfer_validate(&f,&job,copy,&stop)==-ERANGE);
 (void)mdp_info_open;(void)mdp_info_ioctl;(void)mdp_info_release;(void)checksum;
 puts("421 and 422 step preview orders, 200 transfer operations, aperture and ownership checks passed");
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

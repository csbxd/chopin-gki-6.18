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
 (void)mdp_info_open;(void)mdp_info_ioctl;(void)mdp_info_release;(void)checksum;
 puts("421 preview step mutations, aperture, frame coverage and secure request checks passed");
}
'''
runpy.run_path(str(root/'test/camera-domain.py'))['run'](code)

"""Check overlapping DIS, camera, image and IPE MM isolation requests."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[1]
src = (root / "chopin/chopin-disp-bus.h").read_text()
code = r'''
#include <stdio.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t u32;
''' + src + r'''
int main(void) {
 int checks=0;
 for(int isp=0;isp<4;isp++)for(int ipe=0;ipe<4;ipe++)
 for(int marker=0;marker<4;marker++)for(int power=0;power<4;power++)
 for(int raw=0;raw<4;raw++){
  u32 aux=marker<<8,img1=(power&1)?0x1112:0xd,img2=(power&2)?0x1112:0xd;
  u32 stack=raw==0?0:raw==1?0x15:raw==2?0x3f:0xfc003f;
  u32 req=stack|(ipe<<16)|(isp<<14);
  bool imgok=!isp||((isp==1||isp==3)&&marker==3&&(power&1));
  bool ipeok=!ipe||((ipe==1||ipe==3)&&isp==3&&marker==3&&power==3);
  assert(chopin_disp_ipe_blocked(req,0,aux,img1,img2)==!(imgok&&ipeok));checks++;
  assert(chopin_disp_ipe_blocked(req,CHOPIN_DISP_MM_MASK,aux,img1,img2));checks++;
  for(u32 i=0;i<32;i++){
   if(!((1U<<i)&0x0f0017c0))continue;
   assert(chopin_disp_ipe_blocked(req|(1U<<i),0,aux,img1,img2));checks++;
  }
 }
 printf("%d shared DIS/ISP/IPE state checks passed\n",checks);
}
'''
runpy.run_path(str(root / "test/camera-domain.py"))["run"](code)

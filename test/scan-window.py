"""Simulate K10A line counters and EOF around the actual band_window code."""
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
driver=(root/'chopin/chopin-present.c').read_text()
start=driver.index("static long band_window(")
end=driver.index("static long present_ioctl(",start)

code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include "chopin-present.h"
typedef uint64_t u64;
typedef uint32_t u32;
#define __user
#define LINE_IN 0x124
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define clamp_t(t,n,a,b) ((t)(n)<(t)(a)?(t)(a):(t)(n)>(t)(b)?(t)(b):(t)(n))
#define READ_ONCE(v) (v)
#define div_u64(x,y) ((x)/(y))
#define scoped_guard(a,b) for(int once=1;once;once=0)
#define copy_to_user(a,b,n) (!memcpy(a,b,n))
#define copy_from_user(a,b,n) (!memcpy(a,b,n))
struct display {
 struct k10a_pulse pulse;
 u32 active_hz, measured_ns, bands[4], missed, band_timeouts;
 uintptr_t rd[2];
 bool powered;
};
static u64 clock_ns;
static u32 period, lag;
static u64 ktime_get_ns(void){return clock_ns;}
static bool live(struct display* d){return d->powered;}
static bool matches(struct display* d){return d->powered;}
static bool arm(struct display* d) {
 d->pulse.monotonic_ns=clock_ns/period*period;
 d->pulse.sequence=(u32)(clock_ns/period)-2u;
 return true;
}
static u32 readl(uintptr_t reg) {
 u32 line=(clock_ns%period)*2474/period;
 if (line < 74) return 2400;
 line-=74;
 return reg==0x1000+LINE_IN && line>lag ? line-lag : line;
}
static void usleep_range(u32 a,u32 b){assert(b>=a);clock_ns+=1000ull*b;}
''' + driver[start:end] + r'''
int main(void){
 struct display dev={.powered=true,.rd={0,0x1000}};
 u32 periods[]={16493163,10987846,8234855};
 unsigned frames=0;
 for(int rate=0;rate<3;rate++){
  dev.active_hz=60+rate*30;
  dev.measured_ns=period=periods[rate];
  for(lag=0;lag<4;lag++){
   for(unsigned pos=0;pos<2474;pos++){
    struct k10a_band w={0};
    clock_ns=period+pos*(u64)period/2474;
    u32 frame=0;
    for(w.index=0;w.index<4;w.index++){
     assert(!band_window(&dev,&w));
     if (!w.index) frame=w.sequence;
     assert(w.sequence==frame);
     u64 first=(u64)(u32)(frame+2)*period;
     u64 safe_start=first+(74+(w.index+1)*600)*(u64)period/2474;
     u64 next=first+period+(74+w.index*600)*(u64)period/2474;
     assert(clock_ns>=safe_start && clock_ns<next);
     assert(w.cutoff_ns>clock_ns && w.cutoff_ns<=next+period/2474);
     clock_ns+=(pos%2)?820000:1250000;
     assert(clock_ns<w.cutoff_ns);
    }
    assert(!dev.missed && !dev.band_timeouts);
    ++frames;
   }
  }
 }
 struct k10a_band bad={.index=4};
 assert(band_window(&dev,&bad)==-EINVAL);
 dev.powered=false;bad.index=0;assert(band_window(&dev,&bad)==-EIO);
 printf("%u frames, %u bands: 60/90/120 Hz, skew and sequence rollover passed\n",frames,frames*4);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    program=Path(tmp)/'bands'
    subprocess.run(['cc','-Wall','-Werror','-O2','-std=gnu11','-I',root/'chopin',
                    '-x','c','-','-o',program],input=code,text=True,check=True)
    subprocess.run([program],check=True)

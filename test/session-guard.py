"""Compile the real host sampling logic against synthetic sensors, no hardware access."""
import re
import sys
import subprocess
from pathlib import Path
import tempfile

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'tools'))
from chopin_thermal import DOMAINS

src=(root/'chopin/chopin-session.c').read_text()
declarations=src[src.index('#define SESSION_BOOT_LIMIT'):src.index('static DEFINE_MUTEX')]
zones=re.findall(r'"(lvts-[\w-]+)"',declarations)
if sorted(zones)!=sorted('lvts-'+s for _,_,group in DOMAINS.values() for s in group):
    raise SystemExit('sensor list mismatch')
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#define ARRAY_SIZE(x) (sizeof(x)/sizeof((x)[0]))
#define max(a,b) ((a)>(b)?(a):(b))
#define IS_ERR(p) (!(p))
#define PTR_ERR(p) (-19L)
#define pr_err_ratelimited(...) do { } while(0)
#define pr_info_ratelimited(...) do { } while(0)
static int waits, transient[17], sample_errno;
static void usleep_range(int lo,int hi) {
 assert(lo==1000 && hi==1500);
 ++waits;
}
struct power_supply {int usb;};
struct thermal_zone_device {int i;};
static struct power_supply b={0}, u={1};
enum power_supply_property {
 POWER_SUPPLY_PROP_TEMP,POWER_SUPPLY_PROP_CAPACITY,POWER_SUPPLY_PROP_STATUS,
 POWER_SUPPLY_PROP_ONLINE,POWER_SUPPLY_PROP_PRESENT
};
enum {POWER_SUPPLY_STATUS_CHARGING=1,POWER_SUPPLY_STATUS_DISCHARGING=2};
union power_supply_propval {int intval;};
static int values[5], temp[17], missing, fail, no_usb, no_battery;
static struct thermal_zone_device sensors[17];
static struct power_supply *power_supply_get_by_name(const char *name) {
 if (!strcmp(name,"battery")) return no_battery?NULL:&b;
 assert(!strcmp(name,"usb")); return no_usb?NULL:&u;
}
static void power_supply_put(struct power_supply *s){assert(s);}
static int power_supply_get_property(struct power_supply *s,enum power_supply_property p,
                                     union power_supply_propval *v){
 assert(s->usb == (p>=3)); v->intval=values[p]; return (int)p==fail ? -1 : 0;
}
''' + declarations + r'''
static struct thermal_zone_device *thermal_zone_get_zone_by_name(const char *n){
 for(int i=0;i<17;i++) if (!strcmp(n,host_zones[i])) {
   sensors[i].i=i;return i==missing?NULL:&sensors[i];
 }
 return NULL;
}
static int thermal_zone_get_temp(struct thermal_zone_device *z,int *v){
 if (transient[z->i]>0) {--transient[z->i];return sample_errno;}
 *v=temp[z->i];return 0;
}
''' + src[src.index('static int host_supply'):src.index('static void host_watch')] + r'''
static int cases;
static void expect(int result) {
 struct host_sample s={0};assert(host_read(&s)==result);cases++;
}
int main(void){
 missing=fail=-1;
 for(int i=0;i<17;i++) temp[i]=83999;
 values[0]=449;values[1]=11;values[2]=2;values[3]=1;values[4]=1;
 expect(0);values[0]=450;expect(-ERANGE);
 values[3]=0;expect(-ERANGE);values[4]=0;expect(0);
 values[0]=499;expect(0);values[0]=500;expect(-ERANGE);
 values[0]=460;values[2]=1;expect(-ERANGE);values[2]=2;
 for(fail=2;fail<5;fail++) expect(-ERANGE);
 fail=-1;no_usb=1;expect(-ERANGE);no_usb=0;
 values[0]=0;expect(-ENODATA);values[0]=300;
 values[1]=10;expect(-ERANGE);values[1]=50;
 no_battery=1;expect(-ENODEV);no_battery=0;
 for(int i=0;i<17;i++){
   missing=i;expect(-ENODATA);missing=-1;
   temp[i]=84000;expect(-ERANGE);temp[i]=0;expect(-ENODATA);
   temp[i]=64000;expect(0);
   int retryable[]={-ETIMEDOUT,-ENODATA,-EAGAIN};
   for(int n=0;n<3;n++){
     sample_errno=retryable[n];waits=0;transient[i]=1;
     expect(0);assert(waits==1);
     transient[i]=2;waits=0;expect(-ENODATA);assert(waits==1);
     transient[i]=1;waits=0;temp[i]=84000;expect(-ERANGE);
     assert(waits==1);temp[i]=64000;
   }
   sample_errno=-EIO;waits=0;transient[i]=1;
   expect(-ENODATA);assert(waits==0);
   temp[i]=84000;expect(-ERANGE);assert(waits==0);temp[i]=64000;
 }
 sample_errno=-EAGAIN;transient[0]=transient[16]=1;waits=0;
 expect(-ENODATA);assert(waits==1);
 expect(0);assert(waits==1);
 printf("host sensor checks passed: %d\n",cases);
}
'''
with tempfile.TemporaryDirectory() as path:
    target=Path(path)/'guard'
    subprocess.run(['cc','-Wall','-Werror','-x','c','-','-o',target],
                   input=code,text=True,check=True)
    subprocess.run([target],check=True)

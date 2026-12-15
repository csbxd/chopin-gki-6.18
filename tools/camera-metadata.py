"""Export the paired MT6893 sensor metadata from the four GPL kernel drivers.

Pass the trusted imgsensor source directory and a new .h output filename.
Uses a 64-bit little-endian host. No device, camera frames or EEPROM access.
"""
from pathlib import Path
import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import tempfile

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument("imgsensor",type=Path)
parser.add_argument("output",type=Path)
opt=parser.parse_args()
im=opt.imgsensor.resolve()
if sys.byteorder!="little" or struct.calcsize("P")!=8:
    raise SystemExit("expected 64-bit little-endian host")
for f,digest in json.loads(Path(__file__).with_name("camera-table-sources.json").read_text()).items():
    if hashlib.sha256((im/f).read_bytes()).hexdigest()!=digest:
        raise SystemExit("unrecognized input: "+f)

features = ['GET_DEFAULT_FRAME_RATE_BY_SCENARIO', 'GET_MIPI_PIXEL_RATE',
            'GET_PIXEL_CLOCK_FREQ_BY_SCENARIO', 'GET_PERIOD_BY_SCENARIO',
            'GET_CROP_INFO']


def query(source, name):
    start=source.index('case SENSOR_FEATURE_'+name+':')
    level=0
    for tok in re.finditer(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|[{}]|\bbreak\s*;',source[start:],re.S):
        if tok[0]=='{':
            level+=1
        elif tok[0]=='}':
            level-=1
        elif level==0 and tok[0].startswith('break'):
            return source[start:start+tok.end()]+'\n'
        if level<0:
            break
    raise ValueError('missing feature end for '+name)


def metadata(mod,dst):
    sensor,=(im/'src/common/v1_1'/(mod+'_mipi_raw')).glob('*Sensor.c')
    source=sensor.read_text()
    code=r"""
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
#define __user
#define _XIAOMI_CHOPIN_
#define CONFIG_MACH_MT6893 1
#define LOG_ERR(...)
#define pr_debug(...)
#define pr_info(...)
#define pr_err(...)
#include "kd_camera_typedef.h"
#include "kd_imgsensor.h"
#include "kd_imgsensor_define.h"
#include "kd_imgsensor_errcode.h"
"""
    code+=f'#include "{sensor.stem}.h"\n'
    code+="\n#undef LOG_INF\n#define LOG_INF(...)\n"
    for m in re.findall(r'^#define ENABLE_PDAF .*$',source,re.M)[:1]:
        code+=m+'\n'
    i=source.index('static struct imgsensor_info_struct imgsensor_info = {')
    code+=source[i:source.index('\n};',i)+3]+'\n'
    i=source.index('static struct SENSOR_WINSIZE_INFO_STRUCT imgsensor_winsize_info')
    code+=source[i:source.index('\n};',i)+3]+'\n'
    vc='case SENSOR_FEATURE_GET_VC_INFO:' in source
    if vc:
        i=source.index('static struct SENSOR_VC_INFO_STRUCT SENSOR_VC_INFO')
        code+=source[i:source.index('\n};',i)+3]+'\n'
    if 'case SENSOR_FEATURE_GET_VC_INFO2:' in source:
        raise ValueError('native VC2 query now provided, review output')
    for sym in ['get_resolution','get_info','get_default_framerate_by_scenario']:
        i=re.search(r'static\s+kal_uint32\s+'+sym+r'\(',source).start()
        code+=source[i:source.index('\n}',i)+2]+'\n'
    code+=r"""
static void sample(int feature, int scenario, void *dest){
 unsigned long long feature_data[3] = {scenario, (uintptr_t)dest, 0};
 UINT32 *feature_data_32 = (UINT32 *)feature_data;
 struct SENSOR_WINSIZE_INFO_STRUCT *wininfo;
 struct SENSOR_VC_INFO_STRUCT *pvcinfo;
 switch(feature){
"""
    code+=''.join(query(source,k) for k in features)
    if vc:
        code+=query(source,'GET_VC_INFO')
    if mod in ('ov64b40sunny','ov16a1qofilm'):
        code+='#define OV_K10A 1\n'
        code+=''.join(query(source,k) for k in ['GET_GAIN_RANGE_BY_SCENARIO',
                     'GET_BASE_GAIN_ISO_AND_STEP','GET_MIN_SHUTTER_BY_SCENARIO'])
    code+=r"""
 }
 if(feature>=3133 && feature<=3135)
  memcpy(dest,feature_data,sizeof(feature_data));
}
int main(void){
 struct ACDK_SENSOR_INFO_STRUCT info={};
 struct ACDK_SENSOR_RESOLUTION_INFO_STRUCT res={};
 struct ACDK_SENSOR_CONFIG_STRUCT cfg={};
 for (int i=MSDK_SCENARIO_ID_CAMERA_PREVIEW;i<MSDK_SCENARIO_ID_CUSTOM15;i++){
  if(get_info(i,&info,&cfg)!=ERROR_NONE)return 3;
  memcpy((unsigned char*)&info+__builtin_offsetof(struct ACDK_SENSOR_INFO_STRUCT,SensorGrabStartX_PRV)+4*i,&info.SensorGrabStartX,2);
  memcpy((unsigned char*)&info+__builtin_offsetof(struct ACDK_SENSOR_INFO_STRUCT,SensorGrabStartX_PRV)+4*i+2,&info.SensorGrabStartY,2);
  if (i<MSDK_SCENARIO_ID_CUSTOM1){
   *((unsigned char*)&info+__builtin_offsetof(struct ACDK_SENSOR_INFO_STRUCT,MIPIDataLowPwr2HSSettleDelayM0)+i)=info.MIPIDataLowPwr2HighSpeedSettleDelayCount;
   *((unsigned char*)&info+__builtin_offsetof(struct ACDK_SENSOR_INFO_STRUCT,IMGSENSOR_DPCM_TYPE_PRE)+i)=info.DPCM_INFO;
  }
 }
 if(get_resolution(&res)!=ERROR_NONE)return 4;
 _Static_assert(sizeof(info)==296 && sizeof(res)==148,"metadata ABI");
 _Static_assert(SENSOR_FEATURE_SET_DRIVER==3107 && SENSOR_FEATURE_CHECK_SENSOR_ID==3041,"feature ABI");
 _Static_assert(sizeof(struct IMGSENSOR_SENSOR_LIST)==48,"driver list ABI");
 fprintf(stderr,"id=%x info=%zu res=%zu preview=%ux%u full=%ux%u\n",imgsensor_info.sensor_id,sizeof(info),sizeof(res),res.SensorPreviewWidth,res.SensorPreviewHeight,res.SensorFullWidth,res.SensorFullHeight);
 _Static_assert(SENSOR_FEATURE_GET_DEFAULT_FRAME_RATE_BY_SCENARIO==3059 &&
                SENSOR_FEATURE_GET_CROP_INFO==3081 && SENSOR_FEATURE_GET_MIPI_PIXEL_RATE==3111 &&
                SENSOR_FEATURE_SET_MCLK_DRIVE_CURRENT==3123 && ISP_DRIVING_4MA==1 &&
                SENSOR_FEATURE_GET_VC_INFO2==3124 && SENSOR_FEATURE_GET_PIXEL_CLOCK_FREQ_BY_SCENARIO==3129 &&
                SENSOR_FEATURE_GET_PERIOD_BY_SCENARIO==3130, "feature numbers");
 _Static_assert(SENSOR_FEATURE_GET_GAIN_RANGE_BY_SCENARIO==3133 &&
                SENSOR_FEATURE_GET_BASE_GAIN_ISO_AND_STEP==3134 &&
                SENSOR_FEATURE_GET_MIN_SHUTTER_BY_SCENARIO==3135 &&
                SENSOR_FEATURE_GET_VC_INFO==3082 && sizeof(struct SENSOR_VC_INFO_STRUCT)==60 &&
                sizeof(struct SENSOR_VC_INFO2_STRUCT)==122 &&
                sizeof(struct SENSOR_WINSIZE_INFO_STRUCT)==32, "sensor structure size");
 if(info.SensorDrivingCurrent!=ISP_DRIVING_4MA)return 5;
 fwrite(&info,1,sizeof(info),stdout);fwrite(&res,1,sizeof(res),stdout);
 for(int s=0;s<=MSDK_SCENARIO_ID_CUSTOM15;s++){
  struct { u32 fps10, mipi, pclk, period; struct SENSOR_WINSIZE_INFO_STRUCT crop; } v={};
  sample(3059,s,&v.fps10);
  sample(3111,s,&v.mipi);
  sample(3129,s,&v.pclk);
  sample(3130,s,&v.period);
  sample(3081,s,&v.crop);
  if(!s && (!v.fps10 || !v.mipi || !v.pclk || !v.period))return 6;
  fwrite(&v,1,sizeof(v),stdout);
 }
 for(int s=0;s<=MSDK_SCENARIO_ID_CUSTOM15;s++){
  struct SENSOR_VC_INFO_STRUCT desc={};
  sample(3082,s,&desc);
  fwrite(&desc,1,sizeof(desc),stdout);
 }
 u32 info_gain[7]={};
#ifdef OV_K10A
 unsigned long long triple[3]={};
 sample(3133,0,triple);info_gain[0]=triple[1];info_gain[1]=triple[2];
 sample(3134,0,triple);info_gain[2]=triple[0];info_gain[3]=triple[1];info_gain[4]=triple[2];
 sample(3135,0,triple);info_gain[5]=triple[1];info_gain[6]=triple[2];
#endif
 fwrite(info_gain,1,sizeof(info_gain),stdout);
 return 0;
}
"""
    file=dst/(mod+'.c')
    file.write_text(code)
    result=subprocess.run(['cc','-O2','-fno-strict-aliasing','-Werror','-fno-common','-ftrivial-auto-var-init=zero','-I'+str(im/'inc'),'-I'+str(sensor.parent),str(file),'-o',str(dst/mod)],capture_output=True,text=True)
    if result.returncode:
        raise RuntimeError(result.stderr[:800])
    result=subprocess.run([str(dst/mod)],check=True,capture_output=True)
    print(mod,result.stderr.decode().strip())
    if len(result.stdout)!=444+20*48+20*60+28:
        raise ValueError("unexpected ARM64 info or resolution layout")
    return result.stdout

modules=['ov64b40sunny','ov16a1qofilm','gc02m1sunny','imx355sunny']
with tempfile.TemporaryDirectory() as scratch:
    blobs=[metadata(mod,Path(scratch)) for mod in modules]
with opt.output.open('x') as f:
    print('/* SPDX-License-Identifier: GPL-2.0-only */',file=f)
    print('/* MT6893 sensor information. Generated by tools/camera-metadata.py. */',file=f)
    print('static const u8 sensor_metadata[4][444] = {',file=f)
    for mod,blob in zip(modules,blobs):
        blob=blob[:444]
        print('    { /* '+mod+' */',file=f)
        for base in range(0,len(blob),16):
            print('        '+', '.join('0x%02x'%x for x in blob[base:base+16])+',',file=f)
        print('    },',file=f)
    print('};',file=f)
    print('struct sensor_scenario { u32 fps10, mipi, pclk, period; u16 crop[16]; };',file=f)
    print('static const struct sensor_scenario sensor_modes[4][20] = {',file=f)
    for mod,blob in zip(modules,blobs):
        print('    { /* '+mod+' */',file=f)
        for row in struct.iter_unpack('<4I16H',blob[444:1404]):
            values=', '.join(map(str,row[:4]))
            crop=', '.join(map(str,row[4:]))
            print('        { '+values+', { '+crop+' } },',file=f)
        print('    },',file=f)
    print('};',file=f)
    print('static const u16 sensor_vc[4][20][30] = {',file=f)
    for mod,blob in zip(modules,blobs):
        print('    { /* '+mod+' */',file=f)
        for row in struct.iter_unpack('<30H',blob[1404:-28]):
            print('        { '+', '.join(map(str,row))+' },',file=f)
        print('    },',file=f)
    print('};',file=f)
    print('static const u32 sensor_gain[2][7] = {',file=f)
    for blob in blobs[:2]:
        print('    { '+', '.join(map(str,struct.unpack('<7I',blob[-28:])))+' },',file=f)
    print('};',file=f)

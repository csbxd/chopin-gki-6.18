#!/usr/bin/env python3
"""Compare the pinned toolchain trees with existing Android build trees."""
import subprocess as sp, pathlib, sys, json, urllib.request,concurrent.futures
from xml.etree import ElementTree as ET
root=pathlib.Path(__file__).resolve().parent.parent
m=ET.parse(root/'upstream/manifest/default.xml')
def get(p):
 e=m.find('project[@path="'+p+'"]')
 url='https://android.googlesource.com/'+e.get('name')+'/+/'+e.get('revision')+'/?format=JSON'
 data=json.loads(urllib.request.urlopen(url,timeout=45).read()[5:])
 print(p,[(i['name'],i['id']) for i in data['entries'] if i['type']=='tree'])
 if len(sys.argv)>1:
  old=pathlib.Path(sys.argv[1])/p
  for e in data['entries']:
   if e['type']=='tree':
    r=sp.run(['git','-C',old,'rev-parse','HEAD:'+e['name']],capture_output=True,text=True)
    print(e['name'],e['id']==r.stdout.strip())
with concurrent.futures.ThreadPoolExecutor(2) as pool:list(pool.map(get,('prebuilts/clang/host/linux-x86','prebuilts/rust-toolchain/linux-x86')))

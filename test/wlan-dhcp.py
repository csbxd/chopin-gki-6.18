"""Run actual patched IPv4 statistics code on short and valid DHCP datagrams."""
from pathlib import Path
import hashlib,os,subprocess,tempfile,tarfile,sys

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'tools'))
from wlan import DIGEST
archive=Path(os.environ['CHOPIN_WLAN_TAR'])
if hashlib.sha256(archive.read_bytes()).hexdigest()!=DIGEST:
    raise RuntimeError('wrong driver source')
base='drivers/misc/mediatek/connectivity/wlan_drv_gen4m/'
with tempfile.TemporaryDirectory() as td:
    work=Path(td)
    files=['mgmt/stats.c','include/nic/mac.h']
    with tarfile.open(archive) as tar:
        for name in files: tar.extract(base+name,work,filter='data')
    for name in files:
        subprocess.run(['git','apply','--include='+base+name,root/'patches/chopin-wlan.patch'],cwd=work,check=True)
    text=(work/base/'mgmt/stats.c').read_text()
    code=text[text.index('void statsParseUDPInfo('):text.index('void statsLogData(')]
    h=(work/base/'include/nic/mac.h').read_text();a=h.index('struct BOOTP_PROTOCOL {')
    decl=h[a:h.index('\n}',a)+2].replace('}', '} __attribute__((packed));')
    body=r"""
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
struct sk_buff { unsigned flags; };
#define UDP_HDR_LEN 8
#define UDP_PORT_DHCPS 67
#define UDP_PORT_DHCPC 68
#define UDP_PORT_DNS 53
#define DHCP_MAGIC_NUMBER 0x63825363
#define IPVH_VERSION_MASK 0xf0
#define IPVH_VERSION_OFFSET 4
#define IPVERSION 4
#define IP_PRO_ICMP 1
#define IP_PRO_UDP 17
#define EVENT_RX 1
#define EVENT_TX 2
#define TRUE 1
#define ENUM_PKT_UDP 1
#define GLUE_SET_INDEPENDENT_PKT(s,v) ((s)->flags++)
#define GLUE_SET_PKT_IP_ID(s,v) ((void)(s),(void)(v))
#define GLUE_SET_PKT_FLAG(s,v) ((s)->flags++)
#define GLUE_GET_PKT_SEQ_NO(s) 1
#define kalSnprintf snprintf
static char logbuf[512];
#define DBGLOG_LIMITED(t,l,fmt,...) snprintf(logbuf,sizeof(logbuf),fmt,##__VA_ARGS__)
#define WLAN_GET_FIELD_BE32(p,q) (*(q)=((uint32_t)((uint8_t*)(p))[0]<<24)| ((uint32_t)((uint8_t*)(p))[1]<<16)|((uint32_t)((uint8_t*)(p))[2]<<8)|((uint8_t*)(p))[3])
"""
    test=r"""
int main(void) {
    for(unsigned ihl=20;ihl<=60;ihl+=4) {
        unsigned total=ihl+8+236+8;
        uint8_t all[400]={0};
        all[0]=0x40+ihl/4;
        all[2]=total>>8;all[3]=total;
        all[9]=17;
        uint8_t *udp=all+ihl;
        udp[1]=68;udp[3]=67;udp[4]=(total-ihl)>>8;udp[5]=total-ihl;
        uint8_t *options=udp+8+236;
        options[0]=0x63;options[1]=0x82;options[2]=0x53;options[3]=0x63;
        options[4]=53;options[5]=1;options[6]=1;options[7]=255;
        for(unsigned n=20;n<=total;n++) {
            uint8_t *pkt=malloc(n);
            memcpy(pkt,all,n);
            struct sk_buff skb={0};
            logbuf[0]=0;
            statsParseIPV4Info(&skb,pkt,EVENT_TX,n);
            if(n==total)assert(strstr(logbuf,"DHCP") && strstr(logbuf,"DISCOVERY"));
            else assert(!logbuf[0]);
            free(pkt);
        }
        for(unsigned len=0;len<total-ihl;len++) {
            struct sk_buff skb={0};logbuf[0]=0;
            udp[4]=len>>8;udp[5]=len;
            statsParseIPV4Info(&skb,all,EVENT_RX,total);
        }
    }
    return 0;
}
"""
    (work/'check.c').write_text(body+decl+code+test)
    subprocess.run([os.getenv('CC','cc'),'-O2','-fsanitize=address,undefined','-fno-sanitize-recover=all','check.c','-o','check'],cwd=work,check=True)
    subprocess.run([work/'check'],check=True)
print('Actual Gen4m IPv4/DHCP parser passed header options, truncations and UDP lengths')

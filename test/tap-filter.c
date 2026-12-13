// SPDX-License-Identifier: GPL-2.0-only
// Synthetic address tests only. No interface or route operations here.
#define main tap_program_main
#include "../tools/guest-tap.c"
#undef main
#include <assert.h>

static void put(unsigned char *p, const char *ip) {
  assert(inet_pton(AF_INET,ip,p)==1);
}

static void check_address(const char *addr, bool ok) {
  unsigned char frame[64]={0};
  frame[12]=8;
  frame[14]=0x45;
  put(frame+26,ADDRESS);
  put(frame+30,addr);
  assert(eligible(frame,64,true)==ok);
  assert(!eligible(frame,33,true));
  put(frame+26,"10.231.96.3");
  assert(!eligible(frame,64,true));
  put(frame+30,ADDRESS);
  put(frame+26,addr);
  assert(eligible(frame,64,false)==ok);
  frame[12]=0x86;
  frame[13]=0xdd;
  assert(!eligible(frame,64,false));
}

int main(void){
  const char *blocked[]={"127.0.0.1","10.231.96.1","10.0.0.0","172.16.0.1",
    "172.31.255.255","192.168.1.1","169.254.169.254","100.64.0.1","100.127.255.254",
    "0.0.0.0","192.0.2.1","198.18.1.1","198.19.255.254","198.51.100.1","203.0.113.4",
    "224.0.0.1","255.255.255.255"};
  for(size_t i=0;i<sizeof(blocked)/sizeof(*blocked);i++)check_address(blocked[i],false);
  check_address("1.1.1.1",true);
  check_address("8.8.8.8",true);
  check_address("172.32.0.1",true);
  unsigned char arp[64]={0};
  arp[12]=8;arp[13]=6;
  put(arp+28,GATEWAY);
  assert(eligible(arp,42,false));
  assert(!eligible(arp,41,false));
  put(arp+28,ADDRESS);
  assert(eligible(arp,42,true));
  put(arp+28,"10.231.96.3");
  assert(!eligible(arp,42,true));
  puts("IPv4 boundaries and ARP checks passed");
}

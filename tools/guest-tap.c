// SPDX-License-Identifier: GPL-2.0-only
// Android end of a local, USB-attached passt link. No listeners or physical NICs.
// The optional Android link uses its own subnet and framework-managed DHCP.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_tun.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define NIC "tun-chopin"
#define ETHER "eth98"
static bool android_link;
#define TABLE "6195"
#define GATEWAY "10.231.96.1"
#define ADDRESS "10.231.96.2"
#define MAX_FRAME 1514

static volatile sig_atomic_t done;
static void stop(int n) { (void)n; done=1; }
static int ip(char *const args[]) {
  pid_t child=fork();
  if (child<0) return -1;
  if (!child) {
    if (dup2(2,1)<0) _exit(127);
    execv("/system/bin/ip",args);
    _exit(127);
  }
  int status;
  while (waitpid(child,&status,0)<0) if (errno!=EINTR) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#define IP(...) ip((char *const[]){"ip",__VA_ARGS__,NULL})

static int policy(char *op, char *priority, char *from, char *dev) {
  return IP("-4","rule",op,"pref",priority,"iif",dev,"from",from,"lookup",TABLE);
}
static bool active_host(void) {
  char line[256];
  FILE *f=fopen("/sys/firmware/chopin_session","r");
  if (!f) return false;
  char *s=fgets(line,sizeof(line),f);
  fclose(f);
  return s && !strncmp(s,"active=1 stopping=0 ",strlen("active=1 stopping=0 "));
}
static int move_bytes(int fd, unsigned char *buf, size_t n, bool output) {
  while (n && !done) {
    ssize_t k=output ? write(fd,buf,n) : read(fd,buf,n);
    if (k<0 && errno==EINTR) continue;
    if (k<=0) return -1;
    n-=k;buf+=k;
  }
  return n ? -1 : 0;
}
static uint32_t word(const unsigned char *p) {
  uint32_t v;
  memcpy(&v,p,4);
  return ntohl(v);
}
static bool eligible(const unsigned char *frame, size_t size, bool output) {
  if (size<14) return false;
  unsigned type=frame[12]*256u+frame[13];
  uint32_t gw=android_link ? 0x0ae76101 : 0x0ae76001;
  uint32_t addr=gw+1;
  if (type==0x0806) {
    if (size<42) return false;
    uint32_t sender=word(frame+28);
    return sender==gw || sender==addr ||
      (android_link && output && !sender && word(frame+38)==addr);
  }
  if (type!=0x0800 || size<34 || frame[14]>>4!=4) return false;
  uint32_t local=word(frame+(output ? 26 : 30));
  uint32_t peer=word(frame+(output ? 30 : 26));
  // DHCP discovery, offers, acknowledgements and renewal on the Android link.
  if (android_link && frame[14]==0x45 && frame[23]==17 && size>=42 &&
      !(frame[20]&0x3f) && !frame[21]) {
    uint32_t ports=word(frame+34);
    if (output && ports==((68u<<16)|67) && (!local || local==addr) &&
        (peer==UINT32_MAX || peer==gw)) return true;
    if (!output && ports==((67u<<16)|68) && peer==gw &&
        (local==UINT32_MAX || local==addr)) return true;
  }
  if (local!=addr || (peer>>8)==0xc00002 || (peer>>8)==0xc63364 ||
      (peer>>8)==0xcb0071 || (peer>>8)==0xc00000) return false;
  // Exclude loopback, local, shared, link-local, benchmark and multicast space.
  return (peer>>24)!=0 && (peer>>24)!=10 && (peer>>24)!=127 && (peer>>28)<14 &&
    (peer>>22)!=(0x64400000u>>22) && (peer>>16)!=0xa9fe && (peer>>20)!=0xac1 &&
    (peer>>16)!=0xc0a8 && (peer>>17)!=(0xc6120000u>>17);
}
static int relay(int tap) {
  unsigned char buf[MAX_FRAME+4];
  struct pollfd fds[]={{.fd=0,.events=POLLIN},{.fd=tap,.events=POLLIN}};
  while (!done) {
    int avail=poll(fds,2,5000);
    if (avail<0 && errno==EINTR) continue;
    if (avail<0 || (!avail && !active_host())) return 1;
    if (fds[0].revents&(POLLHUP|POLLERR|POLLNVAL)) break;
    if (fds[1].revents&(POLLHUP|POLLERR|POLLNVAL)) return 1;
    if (fds[0].revents&POLLIN) {
      if (move_bytes(0,buf,4,false)) break;
      uint32_t len=word(buf);
      if (len<14 || len>MAX_FRAME || move_bytes(0,buf+4,len,false)) return 1;
      if (eligible(buf+4,len,false) && write(tap,buf+4,len)!=(ssize_t)len) return 1;
    }
    if (fds[1].revents&POLLIN) {
      ssize_t n=read(tap,buf+4,MAX_FRAME);
      if (n<0 && errno==EINTR) continue;
      if (n<=0) return 1;
      if (!eligible(buf+4,n,true)) continue;
      uint32_t be=htonl(n);
      memcpy(buf,&be,4);
      if (move_bytes(1,buf,n+4,true)) break;
    }
  }
  return 0;
}
int main(int argc,char **argv) {
  struct in_addr vm,ds;
  if (!active_host() || geteuid()!=0) return 2;
  android_link=argc==2 && !strcmp(argv[1],"--android");
  if (!android_link && (argc!=3 ||
      inet_pton(AF_INET,argv[1],&vm)!=1 || inet_pton(AF_INET,argv[2],&ds)!=1 ||
      ntohl(vm.s_addr)>>8!=0xc0a8bd || ntohl(ds.s_addr)>>16!=0xac1c)) return 2;
  struct sigaction sa={.sa_handler=stop};
  sigemptyset(&sa.sa_mask);
  sigaction(SIGHUP,&sa,NULL);sigaction(SIGINT,&sa,NULL);sigaction(SIGTERM,&sa,NULL);
  signal(SIGPIPE,SIG_IGN);
  int fd=open("/dev/net/tun",O_RDWR|O_CLOEXEC);
  struct ifreq ifr={.ifr_name=NIC,.ifr_flags=IFF_TAP|IFF_NO_PI|IFF_TUN_EXCL};
  if (android_link) strcpy(ifr.ifr_name,ETHER);
  if (fd<0 || ioctl(fd,TUNSETIFF,&ifr)<0) { perror("lab TAP"); return 3; }
  if (android_link) {
    // EthernetTracker creates the network and owns all address and route state.
    int ret=IP("link","set","dev",ETHER,"mtu","1500","up") ? 4 : relay(fd);
    close(fd);
    return ret;
  }
  int rc=4;
  bool left=false,right=false;
  if (IP("link","set","dev",NIC,"mtu","1500","up") ||
      IP("-4","addr","add",ADDRESS "/30","dev",NIC,"noprefixroute") ||
      IP("-4","route","add",GATEWAY "/32","dev",NIC,"scope","link","table",TABLE) ||
      IP("-4","route","add","default","via",GATEWAY,"dev",NIC,"table",TABLE)) goto finish;
  if (policy("add","6101",argv[1],"br-lab")) goto finish;
  left=true;
  if (policy("add","6102",argv[2],"ds-br0")) goto finish;
  right=true;
  fprintf(stderr,"LAB_TAP_READY\n");
  rc=relay(fd);
finish:
  if (right) policy("del","6102",argv[2],"ds-br0");
  if (left) policy("del","6101",argv[1],"br-lab");
  close(fd); // Nonpersistent TAP and its connected routes go away together.
  return rc;
}

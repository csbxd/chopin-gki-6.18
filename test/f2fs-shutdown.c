// SPDX-License-Identifier: GPL-2.0-only
// QEMU-only test of full-sync shutdown on an ephemeral initramfs loop image.
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/f2fs.h>
#include <linux/loop.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <unistd.h>

#define REQUIRE(x) do { if (!(x)) { perror(#x); return 1; } } while (0)

// ACK 6.18: bytes from the first shutdown-counter byte to the end of
// the superblock: 32 reasons, 16 errors, 258 reserved, 4 CRC bytes.
static int count(int file, int copy) {
  unsigned char value;
  off_t off = (copy + 1) * 4096 - (32 + 16 + 258 + 4);
  if (pread(file, &value, 1, off) != 1) return -1;
  return value;
}
static int trial(void) {
  char model[64] = {0};
  REQUIRE(mount("proc","/proc","proc",0,NULL) == 0);
  REQUIRE(mount("sysfs","/sys","sysfs",0,NULL) == 0);
  int f = open("/proc/device-tree/model", O_RDONLY);
  REQUIRE(f >= 0 && read(f, model, sizeof(model)-1)>0);
  close(f);
  REQUIRE(!strcmp(model, "linux,dummy-virt"));
  int image = open("/loop.img", O_RDWR | O_NOFOLLOW);
  struct stat st;
  REQUIRE(image >= 0 && !fstat(image,&st) && S_ISREG(st.st_mode));
  REQUIRE(count(image,0)==0 && count(image,1)==0);
  REQUIRE(mount("devtmpfs","/dev","devtmpfs",0,NULL)==0);
  int loop = open("/dev/loop0", O_RDWR);
  REQUIRE(loop >= 0 && ioctl(loop, LOOP_SET_FD, image)==0);
  REQUIRE(mount("/dev/loop0", "/scratch", "f2fs", MS_NODEV|MS_NOSUID|MS_NOEXEC, "nodiscard")==0);
  int dir = open("/scratch", O_DIRECTORY|O_RDONLY);
  REQUIRE(dir >= 0);
  int data = openat(dir, "test", O_CREAT|O_EXCL|O_WRONLY, 0600);
  REQUIRE(data >= 0 && write(data, "1234", 4)==4);
  close(data);
  unsigned int flag = F2FS_GOING_DOWN_FULLSYNC;
  REQUIRE(ioctl(dir, F2FS_IOC_SHUTDOWN, &flag)==0);
  int a=count(image,0), b=count(image,1);
  printf("F2FS_AT_RETURN primary=%d backup=%d\n",a,b);
  usleep(250000);
  printf("F2FS_AFTER_WAIT primary=%d backup=%d\n",count(image,0),count(image,1));
  return a!=1 || b!=1;
}
int main(void) {
  if (getpid()!=1) return 2;
  setbuf(stdout,NULL);
  int rc=trial();
  printf("F2FS_FULLSYNC_%s\n",rc ? "FAIL" : "PASS");
  reboot(RB_POWER_OFF);
  return 1;
}

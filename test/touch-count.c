// SPDX-License-Identifier: GPL-2.0-only
// Count complete press/release pairs on the board touch controller only.
// Discard all ABS values. Never grab the device or write events.
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long elapsed_ms(void) {
  struct timespec t;
  if (clock_gettime(CLOCK_BOOTTIME, &t)) return -1;
  return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int main(void) {
  int fd = -1;
  for (int i=0; i<64; i++) {
    char path[64], name[128] = {0};
    struct input_id id;
    snprintf(path, sizeof(path), "/dev/input/event%d", i);
    fd=open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) continue;
    if (ioctl(fd, EVIOCGNAME(sizeof(name)-1), name)>0 &&
        !strcmp(name, "NVTCapacitiveTouchScreen") &&
        !ioctl(fd, EVIOCGID, &id) && id.bustype==BUS_SPI) break;
    close(fd);
    fd=-1;
  }
  if (fd<0) return 2;
  struct pollfd p={.fd=fd,.events=POLLIN};
  long start=elapsed_ms();
  int down=0, pairs=0, drops=0, skip=0;
  if (start<0) return 3;
  while (elapsed_ms()-start<85000) {
    struct input_event e;
    int ret=poll(&p,1,500);
    if (!ret) continue;
    if (ret<0 || !(p.revents&POLLIN) || read(fd,&e,sizeof(e))!=sizeof(e)) return 4;
    if (e.type==EV_SYN && e.code==SYN_DROPPED) {
      drops++;
      down=0;
      skip=1;
    }
    if (e.type==EV_SYN && e.code==SYN_REPORT) skip=0;
    if (skip || e.type!=EV_KEY || e.code!=BTN_TOUCH) continue;
    if (e.value==1) down=1;
    if (!e.value && down) {
      pairs++;
      down=0;
    }
  }
  close(fd);
  printf("touch_pairs=%d dropped=%d duration_ms=%ld\n", pairs,drops,elapsed_ms()-start);
  return 0;
}

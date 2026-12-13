// SPDX-License-Identifier: GPL-2.0-only
// Touch private anonymous memory while the display and two hosted environments
// are active. No physical addresses, block devices or framebuffer access.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>

static long number(const char *path) {
  FILE *f = fopen(path, "r");
  if (!f) return -1;
  long v;
  int ok = fscanf(f, "%ld", &v) == 1;
  fclose(f);
  return ok ? v : -1;
}

static uint32_t sample(size_t i, int pass) {
  return ((uint32_t)i * 2654435761u) ^ ((pass + 1) * 0x9e3779b9u);
}

int main(void) {
  struct utsname name;
  const char *prefix = "6.18.67-android17-6-";
  if (uname(&name) || strncmp(name.release, prefix, strlen(prefix)) ||
      getpagesize() != 4096) return 2;
  alarm(9);
  size_t size = 256u << 20;
  for (int pass = 0; pass < 3; pass++) {
    long pack = number("/sys/class/power_supply/battery/temp");
    FILE *info = fopen("/proc/meminfo", "r");
    long avail = 0;
    char line[128];
    if (!info) return 3;
    while (fgets(line, sizeof(line), info))
      if (sscanf(line, "MemAvailable: %ld", &avail) == 1) break;
    fclose(info);
    if (avail < 1024 * 1024 || pack <= 0 || pack >= 440) return 4;
    volatile uint32_t *buffer = mmap(NULL, size, PROT_READ | PROT_WRITE,
                                     MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (buffer == MAP_FAILED) return 5;
    for (size_t i = 0; i < size / sizeof(*buffer); i++)
      buffer[i] = sample(i, pass);
    usleep(400000);
    for (size_t i = 0; i < size / sizeof(*buffer); i++)
      if (buffer[i] != sample(i, pass)) return 6;
    if (munmap((void *)buffer, size)) return 7;
    printf("buffer round=%d bytes=%zu verified=1\n", pass+1, size);
    fflush(stdout);
  }
  return 0;
}

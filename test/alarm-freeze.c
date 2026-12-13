// SPDX-License-Identifier: GPL-2.0-only
// Explicit, short chopin suspend diagnostic. No RTC time or wakealarm writes.
// Called only on an idle, monitored Android trial after fallback verification.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/timerfd.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

static long ms(clockid_t clock) {
  struct timespec v;
  if (clock_gettime(clock, &v)) return -1;
  return v.tv_sec * 1000 + v.tv_nsec / 1000000;
}

static long count(void) {
  FILE *f = fopen("/sys/power/suspend_stats/success", "r");
  long n = -1;
  if (!f) return -1;
  if (fscanf(f, "%ld", &n) != 1) n = -1;
  fclose(f);
  return n;
}

static int pending_alarm(void) {
  char dev[96];
  FILE *f = fopen("/sys/power/suspend_stats/last_failed_dev", "r");
  if (!f) return 0;
  int found = fgets(dev, sizeof(dev), f) && !strncmp(dev, "alarmtimer.", 11);
  fclose(f);
  return found;
}

static int extended_profile(void) {
  char line[192];
  FILE *f = fopen("/system/etc/init/bootanim.rc", "r");
  if (!f) return 0;
  int service = 0, timed = 0;
  while (fgets(line, sizeof(line), f)) {
    if (!strncmp(line, "service ", 8))
      service = !strcmp(line, "service watchdogd /system/bin/watchdogd 5 25\n");
    if (service && !strcmp(line, "    timeout_period 420\n")) timed = 1;
  }
  fclose(f);
  return timed;
}

int main(int argc, char **argv) {
  struct utsname u;
  long deadline = extended_profile() ? 302000 : 100000;
  setbuf(stdout, NULL);
  if (argc != 2 || strcmp(argv[1], "--short-chopin-trial") || getuid() ||
      uname(&u) || strncmp(u.release, "6.18.67-android17-6-", strlen("6.18.67-android17-6-")) ||
      ms(CLOCK_BOOTTIME) < 40000 || ms(CLOCK_BOOTTIME) > deadline ||
      access("/proc/device-tree/toprgu@10007000/xiaomi,chopin-short-suspend", F_OK) ||
      access("/sys/class/rtc/rtc0/wakealarm", F_OK)) return 2;
  long before = count();
  if (before < 0) return 3;
  int fd = timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_NONBLOCK | TFD_CLOEXEC);
  if (fd < 0) { perror("alarm clock"); return 4; }
  int state = open("/sys/power/state", O_WRONLY | O_CLOEXEC);
  if (state < 0) { perror("power state"); return 5; }
  struct itimerspec arm = {.it_value = {.tv_sec = 5}};
  int retried = 0;
retry:
  ;
  long start = ms(CLOCK_BOOTTIME), mono = ms(CLOCK_MONOTONIC);
  if (timerfd_settime(fd, 0, &arm, NULL)) { perror("arm"); return 6; }
  printf("armed_ms=5000 uptime_ms=%ld before=%ld\n", start, before);
  ssize_t n = write(state, "freeze", 6);
  int error = n < 0 ? errno : 0;
  long elapsed = ms(CLOCK_BOOTTIME) - start, awake = ms(CLOCK_MONOTONIC) - mono;
  long after = count();
  // An Android alarm less than two seconds away makes alarmtimer veto
  // suspend. Let it run, then re-arm our own timer once. Leave all others alone.
  if (error == EBUSY && !retried && start < deadline-12000 && after == before && pending_alarm()) {
    printf("alarmtimer busy, retry once after pending alarm\n");
    retried = 1;
    close(state);
    close(fd);
    usleep(2200000);
    if (count() != before || ms(CLOCK_BOOTTIME) > deadline-7000) return 7;
    fd = timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_NONBLOCK | TFD_CLOEXEC);
    state = open("/sys/power/state", O_WRONLY | O_CLOEXEC);
    if (fd < 0 || state < 0) return 8;
    goto retry;
  }
  uint64_t fired = 0;
  for (int i = 0; i < 130 && !fired; i++) {
    if (read(fd, &fired, sizeof(fired)) == sizeof(fired)) break;
    usleep(10000);
  }
  close(fd);
  close(state);
  printf("freeze_bytes=%zd errno=%d after=%ld elapsed_ms=%ld awake_ms=%ld fired=%lu\n",
         n, error, after, elapsed, awake, (unsigned long)fired);
  return !(n == 6 && after == before + 1 && fired == 1 && elapsed - awake > 3000 &&
           elapsed < 6500);
}

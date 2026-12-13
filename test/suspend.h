// SPDX-License-Identifier: GPL-2.0-only
// Standalone initramfs only. No data mounts, changes to RTC time or automatic sleep.
#include <linux/rtc.h>
#include <linux/watchdog.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>

#define RTC_BASE "/sys/class/rtc/rtc0/"
#define TOUCH_STATE "/sys/bus/spi/devices/spi0.0/reset_state"
static int trial_wdt = -1;
#define PM_STAT "/sys/power/suspend_stats/"

static long pm_number(const char *file) {
  FILE *f = fopen(file, "r");
  long value;
  if (!f) return -1;
  if (fscanf(f, "%ld", &value) != 1) value = -1;
  fclose(f);
  return value;
}

static long pm_ms(clockid_t clock) {
  struct timespec ts;
  if (clock_gettime(clock, &ts)) return -1;
  return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void idle_counts(int phase) {
  report("/sys/devices/system/cpu/cpuidle/current_driver");
  for (int i = 0; i < 8; i++) {
    char path[144];
    snprintf(path, sizeof(path),
             "/sys/devices/system/cpu/cpu%d/cpuidle/state1/s2idle/usage", i);
    long count = pm_number(path);
    if (count >= 0)
      printf("chopin idle phase=%d cpu=%d count=%ld\n", phase, i, count);
  }
}

static int test_alarm(int rtc, int sleep_now) {
  int delay = sleep_now ? 4 : 2;
  char seconds[12];
  struct rtc_wkalrm al = {0};
  if (ioctl(rtc, RTC_WKALM_RD, &al) || al.enabled) {
    puts("chopin rtc alarm busy or unreadable");
    return -1;
  }
  long now = pm_number(RTC_BASE "since_epoch");
  if (now < 1704067200 || now > 4102444800L) {
    puts("chopin rtc clock out of range");
    return -1;
  }
  long start = pm_ms(CLOCK_BOOTTIME);
  long mono = pm_ms(CLOCK_MONOTONIC);
  long before = pm_number(PM_STAT "success");
  snprintf(seconds, sizeof(seconds), "+%d", delay);
  if (attr(RTC_BASE "wakealarm", seconds)) return -1;
  long alarm_at = pm_number(RTC_BASE "wakealarm");
  if (alarm_at < now + delay || alarm_at > now + delay + 1) {
    attr(RTC_BASE "wakealarm", "0");
    puts("chopin rtc alarm readback failed");
    return -1;
  }
  printf("chopin rtc armed=%d freeze=%d\n", delay, sleep_now);
  int failed = sleep_now && attr("/sys/power/state", "freeze");
  long resumed = pm_ms(CLOCK_BOOTTIME) - start;
  long awake = pm_ms(CLOCK_MONOTONIC) - mono;
  struct pollfd p = {.fd=rtc, .events=POLLIN};
  unsigned long event = 0;
  if (poll(&p, 1, (delay + 1) * 1000) > 0 && (p.revents & POLLIN)) {
    if (read(rtc, &event, sizeof(event)) != sizeof(event)) event = 0;
  }
  long elapsed = pm_ms(CLOCK_BOOTTIME) - start;
  long end = pm_number(RTC_BASE "since_epoch");
  long after = pm_number(PM_STAT "success");
  int af = (event & (RTC_AF | RTC_IRQF)) == (RTC_AF | RTC_IRQF);
  int clean = !ioctl(rtc, RTC_WKALM_RD, &al) && !al.enabled;
  if (!clean) attr(RTC_BASE "wakealarm", "0");
  printf("chopin rtc event=%d cleared=%d delta=%ld elapsed_ms=%ld\n",
         af, clean, end-now, elapsed);
  if (sleep_now) {
    printf("chopin freeze write=%d before=%ld after=%ld returned_ms=%ld awake_ms=%ld\n",
           !failed, before, after, resumed, awake);
    report("/sys/power/pm_wakeup_irq");
    report(PM_STAT "last_failed_dev");
    report(PM_STAT "last_failed_step");
    report(PM_STAT "last_failed_errno");
    if (failed || before < 0 || after != before + 1 || resumed < 2500 ||
        resumed > 5500 || elapsed - resumed > 500) return -1;
  }
  return (af && clean && end >= alarm_at && end <= alarm_at + 1 &&
          elapsed >= (delay - 1) * 1000 - 100 && elapsed < (delay + 2) * 1000) ? 0 : -1;
}

static int hold_vcpu(pid_t *child) {
  int s[2], status;
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, s)) return -1;
  *child = fork();
  if (!*child) {
    close(s[0]);
    if (dup2(s[1], STDIN_FILENO) < 0) _exit(127);
    close(s[1]);
    execl("/kvm", "/kvm", "--hold", NULL);
    _exit(127);
  }
  close(s[1]);
  char token;
  if (*child > 0 && read(s[0], &token, 1) == 1 && token == 'R') {
    puts("chopin held KVM ready=42");
    return s[0];
  }
  close(s[0]);
  if (*child > 0) waitpid(*child, &status, 0);
  return -1;
}

static void resume_vcpu(int fd, pid_t child) {
  int status;
  int sent = send(fd, "G", 1, MSG_NOSIGNAL) == 1;
  close(fd);
  if (waitpid(child, &status, 0) == child && status == 0 && sent)
    puts("chopin held KVM continued");
}

static void suspend_trial(void) {
  pid_t child;
  int held = -1;
  if (access("/proc/device-tree/pwrap@10026000/mt6359-pmic/mt6359_rtc/xiaomi,chopin-alarm-only", F_OK) ||
      access("/proc/device-tree/toprgu@10007000/xiaomi,chopin-short-suspend", F_OK)) {
    held = hold_vcpu(&child);
    if (held >= 0) resume_vcpu(held, child);
    return;
  }
  report(RTC_BASE "name");
  report(RTC_BASE "since_epoch");
  report(RTC_BASE "device/power/wakeup");
  report("/sys/power/mem_sleep");
  report("/sys/power/pm_test");
  report(TOUCH_STATE);
  int rtc = open("/dev/rtc0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (rtc < 0) {
    perror("chopin rtc open");
    return;
  }
  // PID 1 retains this descriptor until reboot. Never disable the watchdog.
  int wdt = open("/dev/watchdog0", O_WRONLY | O_CLOEXEC);
  int timeout = 0;
  if (wdt < 0 || ioctl(wdt, WDIOC_GETTIMEOUT, &timeout) || timeout < 20 ||
      ioctl(wdt, WDIOC_KEEPALIVE, 0)) {
    puts("chopin rtc watchdog preflight failed");
    goto out;
  }
  printf("chopin rtc watchdog=%d\n", timeout);
  trial_wdt = wdt;
  report("/sys/firmware/chopin_scanout");
  if (test_alarm(rtc, 0)) goto out;
  puts("chopin rtc alarm PASS");
  if (ioctl(wdt, WDIOC_KEEPALIVE, 0)) goto out;
  held = hold_vcpu(&child);
  if (held < 0) goto out;
  if (SLEEP_TRIAL == 2) {
    if (attr("/sys/power/pm_test", "devices")) goto out;
    long start = pm_ms(CLOCK_MONOTONIC);
    int rc = attr("/sys/power/state", "freeze");
    long elapsed = pm_ms(CLOCK_MONOTONIC) - start;
    int restored = !attr("/sys/power/pm_test", "none");
    printf("chopin devices write=%d reset=%d elapsed_ms=%ld\n", !rc, restored, elapsed);
    report(PM_STAT "last_failed_dev");
    report(PM_STAT "last_failed_step");
    report(PM_STAT "last_failed_errno");
  } else if (SLEEP_TRIAL == 3 || SLEEP_TRIAL == 4) {
    idle_counts(0);
    if (!attr("/sys/power/pm_test", "none") && !test_alarm(rtc, 1))
      puts("chopin freeze RTC PASS");
    idle_counts(1);
  }
out:
  if (wdt >= 0) ioctl(wdt, WDIOC_KEEPALIVE, 0);
  if (held >= 0) resume_vcpu(held, child);
  close(rtc);
  report("/sys/firmware/chopin_scanout");
  report(TOUCH_STATE);
}

// Standalone diagnostic init. No shell, network daemon or disk writes.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/fb.h>
#include <linux/fs.h>
#include <linux/input.h>
#include <linux/tee.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

static void node(const char *path, int major, int minor) {
  if (mknod(path, S_IFCHR | 0600, makedev(major, minor)) && errno != EEXIST)
    perror(path);
}
static void fs(const char *type, const char *path) {
  mkdir(path, 0755);
  if (mount(type, path, type, 0, NULL))
    perror(path);
}
static void report(const char *path) {
  char value[256];
  FILE *file = fopen(path, "r");
  if (!file)
    return;
  if (fgets(value, sizeof(value), file))
    printf("chopin %s %s", path, value);
  fclose(file);
}
static void supply_sample(int phase) {
  FILE *present = fopen("/sys/class/power_supply/usb/present", "r");
  FILE *online = fopen("/sys/class/power_supply/usb/online", "r");
  int p, o;
  if (present && online && fscanf(present, "%d", &p) == 1 &&
      fscanf(online, "%d", &o) == 1)
    printf("chopin usb_supply %d present=%d online=%d\n", phase, p, o);
  if (present) fclose(present);
  if (online) fclose(online);
}

static void battery_sample(int phase) {
  if (access("/sys/class/power_supply/battery", F_OK)) return;
  const char *fields[] = {"capacity", "temp", "voltage_now", "current_now",
                          "current_avg", "charge_counter", "charge_full",
                          "charge_full_design", "cycle_count", "present"};
  for (size_t n = 0; n < sizeof(fields) / sizeof(fields[0]); n++) {
    char path[144];
    snprintf(path, sizeof(path), "/sys/class/power_supply/battery/%s", fields[n]);
    FILE *f = fopen(path, "r");
    int v;
    if (f && fscanf(f, "%d", &v) == 1)
      printf("chopin battery %d %s %d\n", phase, fields[n], v);
    if (f) fclose(f);
  }
}

static void temperatures(int phase) {
  supply_sample(phase);
  battery_sample(phase);
  for (int i = 0; i < 64; i++) {
    char path[128], name[48];
    snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/type", i);
    FILE *f = fopen(path, "r");
    if (!f) continue;
    int ok = fscanf(f, "%47s", name);
    fclose(f);
    if (ok != 1 || strncmp(name, "lvts-", 5)) continue;
    snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/temp", i);
    f = fopen(path, "r");
    int temp;
    if (f && fscanf(f, "%d", &temp) == 1)
      printf("chopin thermal %d %s %d\n", phase, name, temp);
    else
      printf("chopin thermal %d %s unavailable\n", phase, name);
    if (f) fclose(f);
  }
}
static int namespace_test(void) {
  if (unshare(CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS |
              CLONE_NEWPID)) {
    perror("unshare");
    return 1;
  }
  if (mount(NULL, "/", NULL, MS_PRIVATE | MS_REC, NULL) ||
      mount("tmpfs", "/tmp", "tmpfs", 0, "size=1m")) {
    perror("private tmpfs");
    return 2;
  }
  int status;
  pid_t p = fork();
  if (!p)
    _exit(getpid() != 1);
  if (p < 0 || waitpid(p, &status, 0) != p || status)
    return 3;
  puts("PID 1 + private tmpfs + net/ipc/uts namespaces PASS");
  return 0;
}
static void check(const char *name) {
  int pipefd[2], status;
  if (pipe(pipefd)) {
    perror("pipe");
    return;
  }
  pid_t p = fork();
  if (!p) {
    close(pipefd[0]);
    dup2(pipefd[1], 1);
    dup2(1, 2);
    close(pipefd[1]);
    alarm(8);
    if (!strcmp(name, "/vm/linux")) {
      if (chdir("/vm"))
        _exit(127);
      execl(name, name, NULL);
      _exit(127);
    }
    if (!strcmp(name, "namespaces"))
      _exit(namespace_test());
    if (!strcmp(name, "/ksud")) {
      alarm(18);
      setenv("LD_LIBRARY_PATH", "/system/lib64", 1);
      execl(name, name, "debug", "version", NULL);
      _exit(127);
    }
    if (!strcmp(name, "/droidspaces"))
      execl(name, name, "check", "--json", NULL);
    else
      execl(name, name, NULL);
    perror(name);
    _exit(127);
  }
  close(pipefd[1]);
  FILE *f = fdopen(pipefd[0], "r");
  char line[900];
  while (fgets(line, sizeof(line), f)) {
    line[strcspn(line, "\r\n")] = 0;
    printf("chopin %s %s\n", name, line);
  }
  fclose(f);
  if (p < 0 || waitpid(p, &status, 0) != p) {
    perror("child");
    return;
  }
  printf("chopin %s exit=%d signal=%d\n", name,
         WIFEXITED(status) ? WEXITSTATUS(status) : -1,
         WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}
// Query the transport, without opening a trusted application session.
static void tee_version(void) {
  struct tee_ioctl_version_data version = {0};
  if (access("/sys/class/tee/tee0", F_OK))
    return;
  int fd = open("/dev/tee0", O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    perror("chopin tee0");
    return;
  }
  if (ioctl(fd, TEE_IOC_VERSION, &version)) {
    perror("chopin TEE_IOC_VERSION");
  } else if (version.impl_id == TEE_IMPL_ID_OPTEE &&
             (version.gen_caps & TEE_GEN_CAP_GP)) {
    puts("chopin OP-TEE version ioctl PASS");
  } else {
    puts("chopin unexpected TEE implementation");
  }
  close(fd);
}

static void storage(void) {
  if (access("/proc/device-tree/ufshci@11270000", F_OK))
    return;
  for (int i = 0; i < 25 && access("/dev/sdc", F_OK); i++)
    usleep(100000);
  report("/sys/class/block/sdc/size");
  int fd = open("/dev/sdc", O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    perror("chopin UFS sdc");
    return;
  }
  int size = 0;
  char header[8];
  int ok = !ioctl(fd, BLKSSZGET, &size) && size >= 512 && size <= 65536 &&
           pread(fd, header, 8, size) == 8 && !memcmp(header, "EFI PART", 8);
  printf("chopin UFS GPT sector=%d %s\n", size, ok ? "PASS" : "FAIL");
  close(fd);
}

#ifdef ANDROID_CGROUPS
#define CPUGROUP "/dev/cpuctl/droidspaces/probe/"
#define MEMGROUP "/sys/fs/cgroup/droidspaces/probe/"
static long cpu_throttled(void) {
  FILE *file = fopen(CPUGROUP "cpu.stat", "r");
  if (!file) return -1;
  char key[64];
  long value, result = -1;
  while (fscanf(file, "%63s %ld", key, &value) == 2) {
    if (!strcmp(key, "nr_throttled")) result = value;
  }
  fclose(file);
  return result;
}
#endif

static int ds(const char *op) {
  int out = memfd_create("ds-report", MFD_CLOEXEC), status;
  if (out < 0)
    return 1;
  pid_t p = fork();
  if (!p) {
    dup2(out, 1);
    dup2(out, 2);
    int input = open("/dev/null", O_RDONLY);
    if (input >= 0)
      dup2(input, 0);
    alarm(10);
    if (!strcmp(op, "start"))
      execl("/droidspaces", "droidspaces", "--name=probe", "--rootfs=/alpine",
#ifdef ANDROID_CGROUPS
            "--cpus=0.5",
#endif
            "--memory=64M", "--pids-limit=32", "--net=none", "start", NULL);
    else if (!strcmp(op, "run"))
      execl("/droidspaces", "droidspaces", "--name=probe", "run", "/bin/sh",
            "-c",
#ifdef ANDROID_CGROUPS
            "i=0; while test $i -lt 25000; do i=$((i+1)); done; "
#endif
            "test -f /etc/alpine-release && test -d /proc/1 && echo $((6*7)) "
            ">/tmp/result && read n </tmp/result && test \"$n\" = 42 && echo "
            "ALPINE_IO_42_PASS",
            NULL);
    else
      execl("/droidspaces", "droidspaces", "--name=probe", op, NULL);
    _exit(127);
  }
  if (p < 0 || waitpid(p, &status, 0) != p) {
    close(out);
    return 1;
  }
  lseek(out, 0, SEEK_SET);
  FILE *f = fdopen(out, "r");
  char line[256];
  for (int i = 0; i < 20 && fgets(line, sizeof(line), f); i++) {
    line[strcspn(line, "\r\n")] = 0;
    printf("chopin ds-%s %s\n", op, line);
  }
  fclose(f);
  printf("chopin ds-%s status=%d\n", op, status);
  return status;
}

static int attr(const char *path, const char *val) {
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0) {
    perror(path);
    return -1;
  }
  int ok = write(fd, val, strlen(val)) == (ssize_t)strlen(val);
  if (!ok)
    perror(path);
  close(fd);
  return !ok;
}

#ifdef SLEEP_TRIAL
#include "suspend.h"
#ifdef SCAN_DWELL
#include "scan-dwell.h"
#endif
#endif

// Test CDC ACM enumeration only. No shell, command interpreter or host input.
static void usb(void) {
  if (access("/proc/device-tree/mtu3_0@11200000", F_OK))
    return;
  glob_t matches;
  if (glob("/sys/class/udc/*", 0, NULL, &matches)) {
    puts("chopin USB no UDC registered");
    return;
  }
  const char *dir = matches.gl_pathv[0];
  const char *name = strrchr(dir, '/') + 1;
  printf("chopin USB UDC %s\n", name);
  fs("configfs", "/config");
  if (mkdir("/config/usb_gadget/probe", 0700) ||
      chdir("/config/usb_gadget/probe")) {
    perror("chopin USB configfs");
    goto out;
  }
  if (attr("idVendor", "0x1d6b") || attr("idProduct", "0x0104") ||
      mkdir("strings/0x409", 0700) ||
      attr("strings/0x409/product", "chopin ACK diagnostics") ||
      attr("strings/0x409/manufacturer", "Linux") ||
      mkdir("configs/c.1", 0700) || mkdir("functions/acm.usb0", 0700) ||
      symlink("/config/usb_gadget/probe/functions/acm.usb0",
              "configs/c.1/acm.usb0") ||
      attr("UDC", name)) {
    perror("chopin USB setup");
    goto out;
  }
  char state[256];
  snprintf(state, sizeof(state), "%s/state", dir);
  for (int i = 0; i < 6; i++) {
    usleep(600000);
    report(state);
#if SLEEP_TRIAL == 4
    if (i == 2) {
      puts("chopin USB pre-suspend checkpoint");
      suspend_trial();
      puts("chopin USB post-suspend checkpoint");
    }
#endif
  }
  attr("UDC", "\n");
out:
  globfree(&matches);
  if (chdir("/"))
    perror("chdir");
}

// Verify a narrow RGB test stripe, then put back the original pixels.
static void display(void) {
  struct fb_var_screeninfo var;
  struct fb_fix_screeninfo fix;
  if (access("/proc/device-tree/xiaomi,chopin-bootfb", F_OK))
    return;
  int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    perror("chopin fb0");
    return;
  }
  if (ioctl(fd, FBIOGET_VSCREENINFO, &var) ||
      ioctl(fd, FBIOGET_FSCREENINFO, &fix)) {
    perror("chopin framebuffer query");
    close(fd);
    return;
  }
  printf("chopin fb0 %ux%u bpp=%u stride=%u\n", var.xres, var.yres,
         var.bits_per_pixel, fix.line_length);
  if (var.xres != 1080 || var.yres != 2400 || var.bits_per_pixel != 32 ||
      fix.line_length < 4320 || fix.line_length > 8192 ||
      fix.smem_len < fix.line_length * 2400 || var.xoffset || var.yoffset) {
    puts("chopin unexpected framebuffer geometry");
    close(fd);
    return;
  }
  size_t bytes = fix.line_length * 96;
  unsigned char *old = malloc(bytes), *bars = malloc(bytes),
                *readback = malloc(bytes);
  if (old && bars && readback && pread(fd, old, bytes, 0) == (ssize_t)bytes) {
    memcpy(bars, old, bytes);
    for (int y = 0; y < 96; y++) {
      unsigned int *row = (void *)(bars + fix.line_length * y);
      for (int x = 0; x < 1080; x++)
        row[x] = 0xff000000U | (0xffU << ((x / 360) * 8));
    }
    int ok = pwrite(fd, bars, bytes, 0) == (ssize_t)bytes &&
             pread(fd, readback, bytes, 0) == (ssize_t)bytes &&
             !memcmp(bars, readback, bytes);
    sleep(1);
    int restored = pwrite(fd, old, bytes, 0) == (ssize_t)bytes &&
                   pread(fd, readback, bytes, 0) == (ssize_t)bytes &&
                   !memcmp(old, readback, bytes);
    printf("chopin fb0 stripe_readback=%d restored=%d\n", ok, restored);
  } else
    perror("chopin fb0 capture");
  free(old);
  free(bars);
  free(readback);
  close(fd);
}

// Check the declared power-key capability. Do not read input event data.
static void power_key(void) {
  if (access("/proc/device-tree/pwrap@10026000/mt6359-pmic/keys", F_OK))
    return;
  glob_t events = {0};
  int registered = 0, irqs = 0;
  if (!glob("/dev/input/event*", 0, NULL, &events)) {
    for (size_t n = 0; n < events.gl_pathc; n++) {
      int fd = open(events.gl_pathv[n], O_RDONLY | O_CLOEXEC | O_NONBLOCK);
      if (fd < 0) continue;
      char name[64] = {0};
      unsigned char keys[(KEY_CNT + 7) / 8] = {0};
      if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) > 0 &&
          !strcmp(name, "mtk-pmic-keys") &&
          ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) > 0 &&
          (keys[KEY_POWER / 8] & (1u << (KEY_POWER % 8))))
        registered = 1;
      close(fd);
    }
  }
  globfree(&events);
  FILE *f = fopen("/proc/interrupts", "r");
  if (f) {
    char line[512];
    while (fgets(line, sizeof(line), f))
      if (strstr(line, "mtk-pmic-keys")) irqs++;
    fclose(f);
  }
  printf("chopin pmic key_power=%d key_irqs=%d\n", registered, irqs);
}

#ifdef TOUCH_REPROBE
// Original K10A updates volatile touch SRAM about ten seconds after probe.
// On this private diagnostic ramdisk test a second bind only while stuck at A1.
static void retry_touch(void) {
  char state[8] = {0};
  FILE *f = fopen(TOUCH_STATE, "r");
  if (!f) return;
  int stuck = fgets(state, sizeof(state), f) && !strcmp(state, "a1\n");
  fclose(f);
  if (!stuck || trial_wdt < 0 || pm_ms(CLOCK_BOOTTIME) < 10000 ||
      access("/proc/device-tree/xiaomi,chopin-scanout-check", F_OK) ||
      access("/lib/firmware/novatek_nt36672c_k10a_fw02.bin", R_OK) ||
      ioctl(trial_wdt, WDIOC_KEEPALIVE, 0)) return;
  printf("chopin touch retry uptime_ms=%ld\n", pm_ms(CLOCK_BOOTTIME));
  if (attr("/sys/bus/spi/drivers/chopin-touch/unbind", "spi0.0") ||
      attr("/sys/bus/spi/drivers/chopin-touch/bind", "spi0.0")) return;
  puts("chopin touch rebound");
  sleep(2);
  report(TOUCH_STATE);
  ioctl(trial_wdt, WDIOC_KEEPALIVE, 0);
}
#endif

int main(void) {
  if (getpid() != 1)
    return 2;
  mkdir("/dev", 0755);
  node("/dev/console", 5, 1);
  node("/dev/null", 1, 3);
  node("/dev/kmsg", 1, 11);
  int fd = open("/dev/kmsg", O_WRONLY);
  if (fd < 0)
    fd = open("/dev/console", O_WRONLY);
  if (fd >= 0) {
    dup2(fd, 1);
    dup2(fd, 2);
  }
  setbuf(stdout, NULL);
  struct utsname u;
  uname(&u);
  printf("chopin init %s %s uid=%d\n", u.release, u.machine, getuid());
  fs("proc", "/proc");
  fs("sysfs", "/sys");
  if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL)) {
    node("/dev/ptmx", 5, 2);
    node("/dev/urandom", 1, 9);
    node("/dev/zero", 1, 5);
    node("/dev/random", 1, 8);
    FILE *k = fopen("/sys/class/misc/kvm/dev", "r");
    if (k) {
      int a, b;
      if (fscanf(k, "%d:%d", &a, &b) == 2)
        node("/dev/kvm", a, b);
      fclose(k);
    }
  }
  mkdir("/tmp", 01777);
  mkdir("/run", 0755);
  fs("devpts", "/dev/pts");
#ifdef ANDROID_CGROUPS
  mkdir("/dev/cpuctl", 0755);
  if (mount("none", "/dev/cpuctl", "cgroup", MS_NOSUID | MS_NODEV | MS_NOEXEC,
            "cpu"))
    perror("Android cpu hierarchy");
#endif
  fs("cgroup2", "/sys/fs/cgroup");
  fs("pstore", "/sys/fs/pstore");
  report("/sys/devices/system/cpu/online");
  report("/sys/fs/cgroup/cgroup.controllers");
  report("/sys/class/misc/kvm/dev");
  report("/sys/class/tee/tee0/implementation_id");
  report("/sys/class/tee/teepriv0/dev");
  tee_version();
  report("/sys/class/watchdog/watchdog0/dev");
  report("/sys/class/block/sda/size");
  temperatures(1);
#ifdef SLEEP_TRIAL
#if SLEEP_TRIAL == 4
  if (!access("/proc/device-tree/mtu3_0@11200000", F_OK))
    usb();
  else
    suspend_trial();
#else
  suspend_trial();
#endif
#endif
  check("/kvm");
  check("/kvm-io");
  if (!access("/kvm-pmu", X_OK))
    check("/kvm-pmu");
  if (!access("/vm/linux", X_OK))
    check("/vm/linux");
  check("namespaces");
  if (!access("/ksud", X_OK))
    check("/ksud");
  if (access("/droidspaces", X_OK) == 0)
    check("/droidspaces");
  if (!access("/alpine/bin/busybox", X_OK)) {
    setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 1);
    mkdir("/var", 0755);
    mkdir("/var/lib", 0755);
    mkdir("/etc", 0755);
    mkdir("/root", 0700);
    mkdir("/data", 0700);
    mkdir("/data/local", 0700);
    if (!ds("start")) {
#ifdef ANDROID_CGROUPS
      report(CPUGROUP "cpu.cfs_quota_us");
      report(CPUGROUP "cpu.cfs_period_us");
      report(MEMGROUP "memory.max");
      report(MEMGROUP "memory.swap.max");
      report(MEMGROUP "pids.max");
      long start = cpu_throttled();
#endif
      ds("run");
#ifdef ANDROID_CGROUPS
      long end = cpu_throttled();
      printf("chopin CFS throttle before=%ld after=%ld\n", start, end);
#endif
      ds("stop");
    }
  }
  power_key();
  temperatures(2);
  display();
  report("/sys/firmware/chopin_scanout");
#ifdef TOUCH_REPROBE
  retry_touch();
#endif
  storage();
#if SLEEP_TRIAL != 4
  usb();
#endif
#ifdef SCAN_DWELL
  if (scan_dwell()) {
    puts("chopin dwell failed, reboot");
    reboot(RB_AUTOBOOT);
    return 1;
  }
#endif
#ifdef SCAN_COPY_LOAD
  if (!access("/proc/device-tree/xiaomi,chopin-scanout-check", F_OK)) {
    for (int n=1;n<=8;n*=2) {
      if (copy_load(n)) {
        puts("chopin memory test aborted");
        reboot(RB_AUTOBOOT);
        return 1;
      }
      sleep(1);
    }
    if (!observe_display("recovered")) puts("chopin memory test finished");
  }
#endif
  temperatures(3);
#ifdef SLEEP_TRIAL
  report("/sys/bus/spi/devices/spi0.0/reset_state");
#endif
  puts("chopin diagnostic complete");
  sleep(1);
  reboot(RB_AUTOBOOT);
  return 1;
}

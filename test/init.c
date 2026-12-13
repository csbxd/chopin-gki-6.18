// Standalone diagnostic init. No shell, network daemon or disk writes.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    if (!strcmp(name, "namespaces"))
      _exit(namespace_test());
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
  fs("cgroup2", "/sys/fs/cgroup");
  fs("pstore", "/sys/fs/pstore");
  report("/sys/devices/system/cpu/online");
  report("/sys/fs/cgroup/cgroup.controllers");
  report("/sys/class/misc/kvm/dev");
  report("/sys/class/block/sda/size");
  check("/kvm");
  check("namespaces");
  if (access("/droidspaces", X_OK) == 0)
    check("/droidspaces");
  puts("chopin diagnostic complete");
  sleep(1);
  reboot(RB_AUTOBOOT);
  return 1;
}

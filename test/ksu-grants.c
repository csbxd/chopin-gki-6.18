// SPDX-License-Identifier: GPL-2.0-only
// Build against the pinned BakaSU uapi. Read-only policy audit for an
// already privileged lab shell. Does not grant root or request a new grant.
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "uapi/supercall.h"

int main(void) {
  static const char *dirs[] = {"/data/data/cn.classfun.droidvm",
                               "/data/data/com.droidspaces.app"};
  static const char *names[] = {"DroidVM", "DroidSpaces"};
  if (geteuid() != 0)
    return 1;
  int fd = -1;
  // Same driver-FD request as ksud's init_driver_fd(), only on a KSU host.
  syscall(SYS_reboot, KSU_INSTALL_MAGIC1, KSU_INSTALL_MAGIC2, 0, &fd);
  if (fd < 0)
    return 2;
  for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
    struct stat st;
    if (stat(dirs[i], &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid < 10000 || st.st_uid > 19999) {
      close(fd);
      return 3;
    }
    struct ksu_uid_granted_root_cmd query = {.uid = st.st_uid};
    if (ioctl(fd, KSU_IOCTL_UID_GRANTED_ROOT, &query) < 0) {
      close(fd);
      return 4;
    }
    printf("%s policy_granted=%d\n", names[i], query.granted);
  }
  close(fd);
  return 0;
}

// Check timer interrupts, scheduling, process creation and reboot via PSCI.
#include <fcntl.h>
#include <stdio.h>
#include <sys/reboot.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void) {
  if (getpid() != 1)
    return 1;
  struct utsname uts;
  uname(&uts);
  int status;
  int p = fork();
  if (!p) {
    usleep(75000);
    _exit(42);
  }
  if (p > 0 && waitpid(p, &status, 0) == p && WIFEXITED(status) &&
      WEXITSTATUS(status) == 42)
    dprintf(1, "GUEST_TIMER_FORK_42_PASS %s\n", uts.release);
  reboot(RB_POWER_OFF);
  return 1;
}

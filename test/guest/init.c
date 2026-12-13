// Check timer interrupts, scheduling, process creation and reboot via PSCI.
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <sys/reboot.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
static int on_cpu(int id) {
  cpu_set_t allowed;
  CPU_ZERO(&allowed);
  CPU_SET(id, &allowed);
  return sched_setaffinity(0, sizeof(allowed), &allowed) == 0 &&
         sched_getcpu() == id;
}
int main(void) {
  if (getpid() != 1)
    return 1;
  struct utsname uts;
  uname(&uts);
  if (!on_cpu(0)) {
    dprintf(1, "guest could not run on CPU0\n");
    reboot(RB_POWER_OFF);
    return 2;
  }
  pid_t children[VCPUS];
  int passed = 0;
  for (int id = 0; id < VCPUS; id++) {
    children[id] = fork();
    if (!children[id]) {
      if (!on_cpu(id) || usleep(75000) || sched_getcpu() != id)
        _exit(1);
      _exit(42);
    }
  }
  for (int id = 0; id < VCPUS; id++) {
    int status;
    if (children[id] > 0 && waitpid(children[id], &status, 0) == children[id] &&
        WIFEXITED(status) && WEXITSTATUS(status) == 42)
      passed |= 1 << id;
  }
  dprintf(1, "GUEST_CPU_TIMER_MASK=%02x\n", passed);
  if (passed == (1 << VCPUS) - 1 && sched_getcpu() == 0) {
    dprintf(1, "GUEST_AFFINITY_PASS cpus=%d parent=0 child=%d\n", VCPUS,
            VCPUS - 1);
    dprintf(1, "GUEST_TIMER_FORK_42_PASS %s\n", uts.release);
  }
  reboot(RB_POWER_OFF);
  return 1;
}

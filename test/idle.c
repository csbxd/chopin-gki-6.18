// PID 1 for the QEMU trial reboot test. Leave the restart to the kernel.
#include <stdio.h>
#include <unistd.h>

int main(void) {
  if (getpid() != 1)
    return 2;
  puts("chopin: idle userspace reached");
  fflush(stdout);
  for (;;)
    pause();
}

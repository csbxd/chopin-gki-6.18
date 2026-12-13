// One to eight vCPUs, 192 MiB, GICv3 and an output-only polled PL011.
// Only boot the local trusted test guest, with no shared disks or networking.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#define CHECK(x)                                                               \
  ({                                                                           \
    int r = (x);                                                               \
    if (r < 0) {                                                               \
      perror(#x);                                                              \
      exit(1);                                                                 \
    }                                                                          \
    r;                                                                         \
  })
#define SET(reg, val)                                                          \
  do {                                                                         \
    uint64_t value = (val);                                                    \
    struct kvm_one_reg s = {.id = KVM_REG_ARM64 | KVM_REG_SIZE_U64 |           \
                                  KVM_REG_ARM_CORE |                           \
                                  KVM_REG_ARM_CORE_REG(reg),                   \
                            .addr = (uintptr_t)&value};                        \
    CHECK(ioctl(cpu, KVM_SET_ONE_REG, &s));                                    \
  } while (0)

static void load(const char *name, unsigned char *dst, size_t max) {
  FILE *f = fopen(name, "rb");
  if (!f) {
    perror(name);
    exit(1);
  }
  size_t n = fread(dst, 1, max, f);
  if (!n || !feof(f))
    exit(2);
  fclose(f);
  __builtin___clear_cache((char *)dst, (char *)dst + n);
}
static void attribute(int fd, int group, int attr, void *data) {
  struct kvm_device_attr a = {
      .group = group, .attr = attr, .addr = (uintptr_t)data};
  CHECK(ioctl(fd, KVM_SET_DEVICE_ATTR, &a));
}

static int passed;
static void uart(struct kvm_run *run) {
  static const unsigned char id[] = {0x11, 0x10, 0x14, 0,
                                     0x0d, 0xf0, 0x05, 0xb1};
  static char line[240];
  static int used;
  unsigned offset = run->mmio.phys_addr - 0x9000000;
  if (run->mmio.phys_addr < 0x9000000 || run->mmio.phys_addr >= 0x9001000 ||
      run->mmio.len > 8)
    exit(4);
  if (!run->mmio.is_write) {
    memset(run->mmio.data, 0, 8);
    if (offset == 0x18)
      run->mmio.data[0] = 0x90;
    if (offset >= 0xfe0)
      run->mmio.data[0] = id[(offset - 0xfe0) / 4];
  } else if (!offset) {
    char c = run->mmio.data[0];
    if (c == '\r')
      return;
    if (c == '\n' || used == sizeof(line) - 1) {
      line[used] = 0;
      if (strstr(line, "GUEST_TIMER_FORK_42_PASS 6.18."))
        passed = 1;
      puts(line);
      used = 0;
    } else
      line[used++] = c;
  }
}

struct runner {
  int fd, size;
};
static pthread_mutex_t console = PTHREAD_MUTEX_INITIALIZER;

static void *run_cpu(void *opaque) {
  const struct runner *state = opaque;
  int cpu = state->fd, n = state->size;
  struct kvm_run *run =
      mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, cpu, 0);
  if (run == MAP_FAILED)
    exit(3);

  for (;;) {
    if (ioctl(cpu, KVM_RUN, 0) < 0) {
      if (errno == EINTR)
        continue;
      perror("KVM_RUN");
      exit(4);
    }
    pthread_mutex_lock(&console);
    if (run->exit_reason == KVM_EXIT_MMIO)
      uart(run);
    else if (run->exit_reason == KVM_EXIT_SYSTEM_EVENT &&
             run->system_event.type == KVM_SYSTEM_EVENT_SHUTDOWN) {
      puts("guest PSCI shutdown");
      int status = !passed;
      pthread_mutex_unlock(&console);
      exit(status);
    } else {
      printf("unexpected KVM exit %d\n", run->exit_reason);
      exit(5);
    }
    pthread_mutex_unlock(&console);
  }
}

int main(void) {
  setbuf(stdout, NULL);
  int k = CHECK(open("/dev/kvm", O_RDWR | O_CLOEXEC));
  if (CHECK(ioctl(k, KVM_GET_API_VERSION, 0)) != KVM_API_VERSION)
    return 1;
  int vm = CHECK(ioctl(k, KVM_CREATE_VM, 0));
  int maxcpus = CHECK(ioctl(vm, KVM_CHECK_EXTENSION, KVM_CAP_MAX_VCPUS));
  printf("KVM max_vcpus=%d requested=%d\n", maxcpus, VCPUS);
  if (maxcpus && maxcpus < VCPUS)
    return 2;
  const size_t size = 0xc000000;
  unsigned char *ram = mmap(NULL, size, PROT_READ | PROT_WRITE,
                            MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
  if (ram == MAP_FAILED)
    return 1;
  load("Image", ram, 0x08000000);
  if (memcmp(ram + 56, "ARM\x64", 4) || *(uint64_t *)(ram + 8) != 0)
    return 2;
  load("virt.dtb", ram + 0x9e00000, 0x200000);
  load("ram.gz", ram + 0xa000000, 0x2000000);
  struct kvm_userspace_memory_region region = {.guest_phys_addr = 0x40000000,
                                               .memory_size = size,
                                               .userspace_addr =
                                                   (uintptr_t)ram};
  CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &region));
  int cpu = CHECK(ioctl(vm, KVM_CREATE_VCPU, 0));
  struct kvm_vcpu_init vi = {0};
  CHECK(ioctl(vm, KVM_ARM_PREFERRED_TARGET, &vi));
  vi.features[0] |= 1u << KVM_ARM_VCPU_PSCI_0_2;
  CHECK(ioctl(cpu, KVM_ARM_VCPU_INIT, &vi));
  struct runner cores[VCPUS] = {{.fd = cpu}};
  vi.features[0] |= 1u << KVM_ARM_VCPU_POWER_OFF;
  for (int i = 1; i < VCPUS; i++) {
    cores[i].fd = CHECK(ioctl(vm, KVM_CREATE_VCPU, i));
    CHECK(ioctl(cores[i].fd, KVM_ARM_VCPU_INIT, &vi));
  }
  struct kvm_create_device d = {.type = KVM_DEV_TYPE_ARM_VGIC_V3};
  CHECK(ioctl(vm, KVM_CREATE_DEVICE, &d));
  uint64_t dist = 0x8000000, rdist = 0x80a0000;
  uint32_t irqs = 64;
  attribute(d.fd, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_DIST, &dist);
  attribute(d.fd, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_REDIST,
            &rdist);
  attribute(d.fd, KVM_DEV_ARM_VGIC_GRP_NR_IRQS, 0, &irqs);
  attribute(d.fd, KVM_DEV_ARM_VGIC_GRP_CTRL, KVM_DEV_ARM_VGIC_CTRL_INIT, NULL);
  SET(regs.pstate, 0x3c5);
  SET(regs.pc, 0x40000000);
  SET(regs.regs[0], 0x49e00000);
  int n = CHECK(ioctl(k, KVM_GET_VCPU_MMAP_SIZE, 0));
  alarm(20);
  cores[0].size = n;
  for (int i = 1; i < VCPUS; i++) {
    pthread_t worker;
    cores[i].size = n;
    int error = pthread_create(&worker, NULL, run_cpu, &cores[i]);
    if (error) {
      fprintf(stderr, "CPU%d: %s\n", i, strerror(error));
      return 3;
    }
    pthread_detach(worker);
  }
  run_cpu(&cores[0]);
  return 5;
}

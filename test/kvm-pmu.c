// SPDX-License-Identifier: GPL-2.0-only
// Verify the virtual cycle counter on each permitted CPU. Only measure the guest.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <sched.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define REQUIRE(x) do { if (!(x)) { \
  printf("PMU_FAIL line=%d errno=%d\n", __LINE__, errno); return 1; \
} } while (0)
#define SET(field, value) do { \
  uint64_t v = (value); \
  struct kvm_one_reg r = {.id = KVM_REG_ARM64 | KVM_REG_SIZE_U64 | \
    KVM_REG_ARM_CORE | KVM_REG_ARM_CORE_REG(field), .addr=(uintptr_t)&v}; \
  REQUIRE(ioctl(cpu, KVM_SET_ONE_REG, &r) == 0); \
} while (0)

extern const unsigned char pmu_code[], pmu_end[];
asm(".pushsection .rodata\n"
    ".balign 4\npmu_code:\n"
    "mov x3, #0x80000000\n"
    "msr pmcntenclr_el0, x3\n"
    "msr pmccfiltr_el0, xzr\n"  // create the virtual cycle event on older KVM too
    "isb\n"
    "msr pmcntenset_el0, x3\n"
    "mov x4, #5\n"  // reset the guest cycle counter, enable counting
    "msr pmcr_el0, x4\n"
    "isb\n"
    "mrs x5, pmccntr_el0\n"
    "mov x6, #32768\n"
    "1: subs x6, x6, #1\n"
    "b.ne 1b\n"
    "isb\n"
    "mrs x7, pmccntr_el0\n"
    "msr pmcntenclr_el0, x3\n"
    "isb\n"
    "mrs x8, pmccntr_el0\n"
    "mov x6, #4096\n"
    "2: subs x6, x6, #1\n"
    "b.ne 2b\n"
    "isb\n"
    "mrs x9, pmccntr_el0\n"
    "stp x5, x7, [x2]\n"
    "stp x8, x9, [x2,#16]\n"
    "dsb sy\n"
    "mov w0, #42\n"
    "str w0, [x1]\n"
    "b .\n"
    "pmu_end:\n.popsection\n");

static int attr(int fd, uint32_t group, uint64_t id, void *arg) {
  struct kvm_device_attr a = {.group=group, .attr=id, .addr=(uintptr_t)arg};
  return ioctl(fd, KVM_SET_DEVICE_ATTR, &a);
}

static int run_one(int host) {
  cpu_set_t s;
  CPU_ZERO(&s);
  CPU_SET(host, &s);
  REQUIRE(!sched_setaffinity(0, sizeof(s), &s));
  int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
  REQUIRE(kvm >= 0 && ioctl(kvm, KVM_GET_API_VERSION, 0) == KVM_API_VERSION);
  if (ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_ARM_PMU_V3) != 1) return 77;
  int vm = ioctl(kvm, KVM_CREATE_VM, 0);
  REQUIRE(vm >= 0);
  unsigned char *mem = mmap(NULL, 65536, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  REQUIRE(mem != MAP_FAILED);
  memcpy(mem, pmu_code, pmu_end-pmu_code);
  __builtin___clear_cache((char *)mem, (char *)mem + (pmu_end-pmu_code));
  struct kvm_userspace_memory_region region = {.guest_phys_addr=0x10000,
    .memory_size=65536, .userspace_addr=(uintptr_t)mem};
  REQUIRE(!ioctl(vm, KVM_SET_USER_MEMORY_REGION, &region));
  struct kvm_vcpu_init target = {0};
  int cpu = ioctl(vm, KVM_CREATE_VCPU, 0);
  REQUIRE(cpu >= 0 && !ioctl(vm, KVM_ARM_PREFERRED_TARGET, &target));
  target.features[0] |= (1u << KVM_ARM_VCPU_PMU_V3) | (1u << KVM_ARM_VCPU_PSCI_0_2);
  REQUIRE(!ioctl(cpu, KVM_ARM_VCPU_INIT, &target));
  struct kvm_create_device gic = {.type=KVM_DEV_TYPE_ARM_VGIC_V3};
  REQUIRE(!ioctl(vm, KVM_CREATE_DEVICE, &gic));
  uint64_t dist = 0x8000000, redist = 0x80a0000;
  uint32_t irq = 23;
  REQUIRE(!attr(gic.fd, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_DIST, &dist));
  REQUIRE(!attr(gic.fd, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_REDIST, &redist));
  REQUIRE(!attr(gic.fd, KVM_DEV_ARM_VGIC_GRP_CTRL, KVM_DEV_ARM_VGIC_CTRL_INIT, NULL));
  REQUIRE(!attr(cpu, KVM_ARM_VCPU_PMU_V3_CTRL, KVM_ARM_VCPU_PMU_V3_IRQ, &irq));
  REQUIRE(!attr(cpu, KVM_ARM_VCPU_PMU_V3_CTRL, KVM_ARM_VCPU_PMU_V3_INIT, NULL));
  SET(regs.pc, 0x10000);
  SET(regs.pstate, 0x3c5);
  SET(regs.regs[1], 0x40000);
  SET(regs.regs[2], 0x18000);
  int n = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
  REQUIRE(n > 0);
  struct kvm_run *run = mmap(NULL,n,PROT_READ | PROT_WRITE,MAP_SHARED,cpu,0);
  REQUIRE(run != MAP_FAILED);
  int ret;
  do { ret = ioctl(cpu, KVM_RUN, 0); } while (ret < 0 && errno == EINTR);
  REQUIRE(!ret && run->exit_reason == KVM_EXIT_MMIO && run->mmio.is_write &&
          run->mmio.phys_addr == 0x40000 && run->mmio.len == 4 && run->mmio.data[0] == 42);
  uint64_t saved[4];
  memcpy(saved, mem+0x8000, sizeof(saved));
  printf("PMU cpu=%d advanced=%d stopped=%d\n",host,saved[1]>saved[0],saved[2]==saved[3]);
  return !(sched_getcpu() == host && saved[1] > saved[0] && saved[2] == saved[3]);
}

int main(void) {
  setbuf(stdout, NULL);
  cpu_set_t allowed;
  REQUIRE(!sched_getaffinity(0, sizeof(allowed), &allowed));
  int count=0, failed=0, status;
  for (int i=0; i<CPU_SETSIZE; i++) {
    if (!CPU_ISSET(i, &allowed)) continue;
    pid_t p = fork();
    if (!p) {
      alarm(2);
      _exit(run_one(i));
    }
    REQUIRE(p > 0 && waitpid(p, &status, 0) == p && WIFEXITED(status));
    if (WEXITSTATUS(status) == 77) {
      puts("PMU_UNAVAILABLE");
      return 77;
    }
    if (WEXITSTATUS(status)) failed++;
    count++;
  }
  REQUIRE(count > 0);
  if (failed) {
    printf("PMU_FAILED cpus=%d failed=%d\n", count, failed);
    return 1;
  }
  printf("PMU_PASS cpus=%d\n", count);
  return 0;
}

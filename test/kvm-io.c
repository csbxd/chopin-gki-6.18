// SPDX-License-Identifier: GPL-2.0-only
// Standalone KVM loopback. No disk, external network or passthrough devices.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <linux/vhost.h>
#include <linux/virtio_config.h>
#include <poll.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define REQUIRE(test)                                                          \
  do {                                                                         \
    if (!(test)) {                                                             \
      fprintf(stderr, "FAIL line=%d %s errno=%d\n", __LINE__, #test, errno);   \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)
#define REG(field, v)                                                          \
  do {                                                                         \
    uint64_t tmp = (v);                                                        \
    struct kvm_one_reg reg = {.id = KVM_REG_ARM64 | KVM_REG_SIZE_U64 |         \
                                    KVM_REG_ARM_CORE |                         \
                                    KVM_REG_ARM_CORE_REG(field),               \
                              .addr = (uintptr_t)&tmp};                        \
    REQUIRE(ioctl(cpu, KVM_SET_ONE_REG, &reg) == 0);                           \
  } while (0)
#define CAP(name)                                                              \
  printf("CAP " #name " %d\n", ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_##name))

enum {
  CODE = 0x10000,
  RAM = 0x20000,
  REPORT = 0x40000,
  DOORBELL = 0x50000,
  DIST = 0x8000000
};

// x1: exit MMIO, x2: tracked memory, x3: eventfd MMIO, x4-x6: GICv3,
// x7: separate tracked page. Mask IRQ delivery and inspect SPI32's pending bit.
extern const unsigned char program[], program_end[];
asm(".pushsection .rodata\n"
    ".balign 4\n"
    "program:\n"
    "mov w0, #2\n"
    "str w0, [x5]\n" // configure only this virtual SPI as edge
    "dsb sy\n"
    "ldr w0, [x4]\n" // pending bank starts empty
    "str w0, [x1]\n"
    "mov w0, #42\n"
    "str w0, [x2]\n"
    "dsb sy\n"
    "str w0, [x3]\n" // consumed in kernel
    "str w0, [x1]\n"
    "ldr w0, [x4]\n" // host signalled irqfd
    "str w0, [x1]\n"
    "str w0, [x6]\n" // clear pending SPI
    "dsb sy\n"
    "ldr w0, [x4]\n"
    "str w0, [x1]\n"
    "mov w0, #65\n"
    "str w0, [x2]\n" // same page must be tracked again
    "dsb sy\n"
    "str w0, [x1]\n"
    "mov w0, #77\n"
    "str w0, [x7]\n"
    "dsb sy\n"
    "str w0, [x3]\n" // nonmatching value must exit to userspace
    "mov w0, #42\n"
    "str w0, [x3]\n" // deassigned doorbell must exit too
#ifdef KVM_IO_LEVEL
    // SPI33 stays level-triggered. Enable Group 1 delivery at both ends.
    "mov w0, #2\n"
    "str w0, [x8, #0x84]\n"
    "str w0, [x8, #0x104]\n"
    "mov w0, #0x12\n"
    "str w0, [x8]\n"
    "dsb sy\n"
    "mov x0, #255\n"
    "msr ICC_PMR_EL1, x0\n"
    "mov x0, #1\n"
    "msr ICC_IGRPEN1_EL1, x0\n"
    "msr ICC_CTLR_EL1, xzr\n"
    "isb\n"
    "ldr w0, [x5]\n" // SPI32 edge, SPI33 level
    "str w0, [x1]\n"
    ".rept 2\n"
    "mrs x0, ICC_IAR1_EL1\n"
    "dsb sy\n"
#ifndef KVM_IO_DIRECT_EOI
    "str w0, [x1]\n" // host checks that no resample was generated before EOI
#endif
    "msr ICC_EOIR1_EL1, x0\n"
    "isb\n"
#ifdef KVM_IO_DIRECT_EOI
    "str w0, [x1]\n"
#else
    "str wzr, [x1]\n"
#endif
    "mrs x0, ICC_IAR1_EL1\n"
    "str w0, [x1]\n" // 1023: no pending interrupt
    ".endr\n"
    "mrs x0, ICC_IAR1_EL1\n"
    "str w0, [x1]\n" // detached irqfd must have no effect
#endif
    "b .\n"
    "program_end:\n"
    ".popsection\n");

static void attr(int fd, int group, int id, void *value) {
  struct kvm_device_attr a = {
      .group = group, .attr = id, .addr = (uintptr_t)value};
  REQUIRE(ioctl(fd, KVM_SET_DEVICE_ATTR, &a) == 0);
}

static void expect_mmio(int cpu, struct kvm_run *run, uint64_t addr,
                        uint32_t val) {
  int rc;
  do {
    rc = ioctl(cpu, KVM_RUN, 0);
  } while (rc == -1 && errno == EINTR);
  REQUIRE(rc == 0 && run->exit_reason == KVM_EXIT_MMIO);
  uint32_t data;
  memcpy(&data, run->mmio.data, sizeof(data));
  printf("MMIO addr=%llx data=%x\n", (unsigned long long)run->mmio.phys_addr,
         data);
  REQUIRE(run->mmio.phys_addr == addr && run->mmio.is_write &&
          run->mmio.len == 4 && data == val);
}

static void dirty(int vm, uint64_t expected) {
  uint64_t bits = 0;
  struct kvm_dirty_log log = {.slot = 1, .dirty_bitmap = &bits};
  REQUIRE(ioctl(vm, KVM_GET_DIRTY_LOG, &log) == 0);
  printf("DIRTY mask=%llx\n", (unsigned long long)bits);
  REQUIRE(bits == expected);
}

static int vhost(const char *device) {
  int fd = open(device, O_RDWR | O_CLOEXEC);
  uint64_t features = 0, selected = UINT64_C(1) << VIRTIO_F_VERSION_1;
  int ok = fd >= 0 && !ioctl(fd, VHOST_SET_OWNER, 0) &&
           !ioctl(fd, VHOST_GET_FEATURES, &features) && (features & selected) &&
           !ioctl(fd, VHOST_SET_FEATURES, &selected);
  printf("VHOST %s negotiation=%d errno=%d\n", device, ok, ok ? 0 : errno);
  if (fd >= 0)
    close(fd);
  return ok;
}

int main(void) {
  setbuf(stdout, NULL);
  alarm(7);
  int net = vhost("/dev/vhost-net");
  int vsock = vhost("/dev/vhost-vsock");
  int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
  REQUIRE(kvm >= 0 && ioctl(kvm, KVM_GET_API_VERSION, 0) == KVM_API_VERSION);
  CAP(USER_MEMORY);
  CAP(NR_MEMSLOTS);
  CAP(MAX_VCPUS);
  CAP(IRQFD);
  CAP(IRQFD_RESAMPLE);
  CAP(IOEVENTFD);
  CAP(IRQ_ROUTING);
  CAP(ARM_PSCI_0_2);
  CAP(ARM_VM_IPA_SIZE);
  CAP(ARM_PMU_V3);
  CAP(ARM_SVE);
  CAP(ARM_MTE);
#ifdef KVM_CAP_ARM_EL2
  CAP(ARM_EL2);
#endif
  int vm = ioctl(kvm, KVM_CREATE_VM, 0);
  REQUIRE(vm >= 0);
  size_t page = sysconf(_SC_PAGESIZE);
  REQUIRE(page >= 4096 && page <= 16384);
  unsigned char *mem = mmap(NULL, 4 * page, PROT_READ | PROT_WRITE,
                            MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
  REQUIRE(mem != MAP_FAILED);
  size_t bytes = (uintptr_t)program_end - (uintptr_t)program;
  REQUIRE(bytes != 0 && bytes <= page);
  memcpy(mem, program, bytes);
  __builtin___clear_cache((char *)mem, (char *)mem + bytes);
  struct kvm_userspace_memory_region slot = {.slot = 0,
                                             .guest_phys_addr = CODE,
                                             .memory_size = page,
                                             .userspace_addr = (uintptr_t)mem};
  REQUIRE(!ioctl(vm, KVM_SET_USER_MEMORY_REGION, &slot));
  slot.slot = 1;
  slot.guest_phys_addr = RAM;
  slot.memory_size = 3 * page;
  slot.userspace_addr = (uintptr_t)(mem + page);
  slot.flags = KVM_MEM_LOG_DIRTY_PAGES;
  REQUIRE(!ioctl(vm, KVM_SET_USER_MEMORY_REGION, &slot));

  int cpu = ioctl(vm, KVM_CREATE_VCPU, 0);
  struct kvm_vcpu_init vi = {0};
  REQUIRE(cpu >= 0 && !ioctl(vm, KVM_ARM_PREFERRED_TARGET, &vi));
  vi.features[0] |= 1u << KVM_ARM_VCPU_PSCI_0_2;
  REQUIRE(!ioctl(cpu, KVM_ARM_VCPU_INIT, &vi));
  struct kvm_create_device gic = {.type = KVM_DEV_TYPE_ARM_VGIC_V3};
  REQUIRE(!ioctl(vm, KVM_CREATE_DEVICE, &gic));
  uint64_t dist = DIST, rdist = 0x80a0000;
  uint32_t nirq = 64;
  attr(gic.fd, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_DIST, &dist);
  attr(gic.fd, KVM_DEV_ARM_VGIC_GRP_ADDR, KVM_VGIC_V3_ADDR_TYPE_REDIST, &rdist);
  attr(gic.fd, KVM_DEV_ARM_VGIC_GRP_NR_IRQS, 0, &nirq);
  attr(gic.fd, KVM_DEV_ARM_VGIC_GRP_CTRL, KVM_DEV_ARM_VGIC_CTRL_INIT, NULL);

  int out = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC),
      in = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  REQUIRE(out >= 0 && in >= 0);
  struct kvm_ioeventfd notify = {.addr = DOORBELL,
                                 .len = 4,
                                 .fd = out,
                                 .datamatch = 42,
                                 .flags = KVM_IOEVENTFD_FLAG_DATAMATCH};
  struct kvm_irqfd irq = {.fd = in, .gsi = 0};
  REQUIRE(!ioctl(vm, KVM_IOEVENTFD, &notify));
  REQUIRE(!ioctl(vm, KVM_IRQFD, &irq));
  REG(regs.pc, CODE);
  REG(regs.pstate, 0x3c5);
  REG(regs.regs[1], REPORT);
  REG(regs.regs[2], RAM + page);
  REG(regs.regs[3], DOORBELL);
  REG(regs.regs[4], DIST + 0x204);
  REG(regs.regs[5], DIST + 0xc08);
  REG(regs.regs[6], DIST + 0x284);
  REG(regs.regs[7], RAM + 2 * page);
#ifdef KVM_IO_LEVEL
  REG(regs.regs[8], DIST);
#endif
  int n = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
  REQUIRE(n > 0);
  struct kvm_run *run =
      mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, cpu, 0);
  REQUIRE(run != MAP_FAILED);
  expect_mmio(cpu, run, REPORT, 0);
  dirty(vm, 0);
  expect_mmio(cpu, run, REPORT, 42);
  REQUIRE(*(volatile uint32_t *)(mem + 2 * page) == 42);
  // The bare-metal vCPU runs with stage-1 MMU and caches off. Drop the
  // clean host line before allowing its second write to the same address.
  // This test-only maintenance does not change guest or host cache policy.
#ifndef KVM_IO_BARRIER_ONLY
  asm volatile("dc civac, %0\n dsb sy" ::"r"(mem + 2 * page) : "memory");
#endif
  uint64_t count;
  REQUIRE(read(out, &count, sizeof(count)) == sizeof(count) && count == 1);
  dirty(vm, 2);
  dirty(vm, 0);
  REQUIRE(write(in, &count, sizeof(count)) == sizeof(count));
  expect_mmio(cpu, run, REPORT, 1);
  expect_mmio(cpu, run, REPORT, 0);
  irq.flags = KVM_IRQFD_FLAG_DEASSIGN;
  REQUIRE(!ioctl(vm, KVM_IRQFD, &irq));
  puts("IRQFD_SPI32_PENDING_CLEAR_PASS");
  expect_mmio(cpu, run, REPORT, 65);
#ifdef KVM_IO_READBACK_SYNC
  // A speculative fill can repopulate the clean host line between the
  // first invalidation and the guest's non-cacheable store. Resynchronize
  // this private test page after KVM_RUN as well as before it.
  asm volatile("dc civac, %0\n dsb sy" ::"r"(mem + 2 * page) : "memory");
#endif
  REQUIRE(*(volatile uint32_t *)(mem + 2 * page) == 65);
  dirty(vm, 2);
  dirty(vm, 0);
  expect_mmio(cpu, run, DOORBELL, 77);
  REQUIRE(*(volatile uint32_t *)(mem + 3 * page) == 77);
  dirty(vm, 4);
  dirty(vm, 0);
  puts("DIRTY_LOG_REPROTECT_PASS");
  notify.flags |= KVM_IOEVENTFD_FLAG_DEASSIGN;
  REQUIRE(!ioctl(vm, KVM_IOEVENTFD, &notify));
  expect_mmio(cpu, run, DOORBELL, 42);
  REQUIRE(read(out, &count, sizeof(count)) == -1 && errno == EAGAIN);
  puts("IOEVENTFD_MATCH_DEASSIGN_PASS");
#ifdef KVM_IO_LEVEL
  REQUIRE(ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_IRQFD_RESAMPLE) == 1);
#ifdef KVM_LEVEL_AFFINITY
  printf("LEVEL_CPU before=%d\n", sched_getcpu());
#endif
  int ack = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  REQUIRE(ack >= 0);
  struct kvm_irqfd level = {.fd = in, .resamplefd = ack, .gsi = 1,
                            .flags = KVM_IRQFD_FLAG_RESAMPLE};
  REQUIRE(!ioctl(vm, KVM_IRQFD, &level));
  expect_mmio(cpu, run, REPORT, 2);
  for (int i = 0; i < 2; i++) {
    REQUIRE(eventfd_write(in, 1) == 0);
    expect_mmio(cpu, run, REPORT, 33);
#ifndef KVM_IO_DIRECT_EOI
    REQUIRE(eventfd_read(ack, &count) == -1 && errno == EAGAIN);
    expect_mmio(cpu, run, REPORT, 0);
#endif
    struct pollfd p = {.fd = ack, .events = POLLIN};
    int ready = poll(&p, 1, 500);
#ifdef KVM_LEVEL_AFFINITY
    printf("LEVEL_CPU round=%d cpu=%d poll=%d\n", i+1, sched_getcpu(), ready);
#endif
    REQUIRE(ready == 1 && p.revents == POLLIN);
    REQUIRE(eventfd_read(ack, &count) == 0 && count == 1);
    expect_mmio(cpu, run, REPORT, 1023);
    printf("LEVEL_SPI33 round=%d resample=1 idle=1023\n", i+1);
  }
  level.flags = KVM_IRQFD_FLAG_DEASSIGN;
  REQUIRE(!ioctl(vm, KVM_IRQFD, &level));
  REQUIRE(eventfd_write(in, 1) == 0);
  expect_mmio(cpu, run, REPORT, 1023);
  REQUIRE(eventfd_read(in, &count) == 0 && count == 1);
  REQUIRE(eventfd_read(ack, &count) == -1 && errno == EAGAIN);
  close(ack);
  puts("IRQFD_LEVEL_RESAMPLE_DEASSIGN_PASS");
#endif
  alarm(0);
  munmap(run, n);
  close(in);
  close(out);
  close(gic.fd);
  close(cpu);
  close(vm);
  close(kvm);
  munmap(mem, 4 * page);
  return net && vsock ? 0 : 2;
}

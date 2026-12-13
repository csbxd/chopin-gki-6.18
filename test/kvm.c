#include <fcntl.h>
#include <linux/kvm.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#define CHECK(call)                                                            \
  ({                                                                           \
    int result = (call);                                                       \
    if (result < 0) {                                                          \
      perror(#call);                                                           \
      return 1;                                                                \
    }                                                                          \
    result;                                                                    \
  })
#define SETREG(field, val)                                                     \
  do {                                                                         \
    uint64_t r = (val);                                                        \
    struct kvm_one_reg reg = {.id = KVM_REG_ARM64 | KVM_REG_SIZE_U64 |         \
                                    KVM_REG_ARM_CORE |                         \
                                    KVM_REG_ARM_CORE_REG(field),               \
                              .addr = (uintptr_t)&r};                          \
    CHECK(ioctl(vcpu, KVM_SET_ONE_REG, &reg));                                 \
  } while (0)
int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  int k = CHECK(open("/dev/kvm", O_RDWR | O_CLOEXEC));
  int ver = CHECK(ioctl(k, KVM_GET_API_VERSION, 0));
  printf("KVM API %d\n", ver);
  if (ver != KVM_API_VERSION)
    return 2;
  int vm = CHECK(ioctl(k, KVM_CREATE_VM, 0));
  puts("VM created");
  struct kvm_vcpu_init init = {0};
  CHECK(ioctl(vm, KVM_ARM_PREFERRED_TARGET, &init));
  printf("target=%u\n", init.target);
  int vcpu = CHECK(ioctl(vm, KVM_CREATE_VCPU, 0));
  CHECK(ioctl(vcpu, KVM_ARM_VCPU_INIT, &init));
  puts("vCPU initialized");
  size_t size = 65536;
  void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED) {
    perror("memory");
    return 3;
  }
  struct kvm_userspace_memory_region slot = {.slot = 0,
                                             .guest_phys_addr = 0x10000,
                                             .memory_size = size,
                                             .userspace_addr = (uintptr_t)mem};
  uint32_t code[] = {0x52800540, 0xb9000020,
                     0x14000000}; /* mov w0,42; str w0,[x1]; b . */
  memcpy(mem, code, sizeof(code));
  __builtin___clear_cache((char *)mem, (char *)mem + sizeof(code));
  CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &slot));
  SETREG(regs.pc, 0x10000);
  SETREG(regs.pstate, 0x3c5);
  SETREG(regs.regs[1], 0x40000);
  int n = CHECK(ioctl(k, KVM_GET_VCPU_MMAP_SIZE, 0));
  struct kvm_run *run =
      mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, vcpu, 0);
  if (run == MAP_FAILED) {
    perror("run");
    return 4;
  }
  alarm(3);
  CHECK(ioctl(vcpu, KVM_RUN, 0));
  alarm(0);
  uint32_t value = 0;
  int ok = 0;
  if (run->exit_reason == KVM_EXIT_MMIO) {
    memcpy(&value, run->mmio.data, 4);
    ok = run->mmio.is_write && run->mmio.len == 4 &&
         run->mmio.phys_addr == 0x40000 && value == 42;
  }
  printf("KVM guest exit=%u result=%u %s\n", run->exit_reason, value,
         ok ? "PASS" : "FAIL");
  munmap(run, n);
  close(vcpu);
  close(vm);
  close(k);
  munmap(mem, size);
  return ok ? 0 : 5;
}

#!/bin/bash
# Build a small disposable arm64 Linux guest from the same unmodified ACK source.
set -euo pipefail
ws=$(realpath "${1:?Kleaf workspace}")
out=$(realpath -m "${2:?guest output directory}")
test "$(git -C "$ws/common" rev-parse HEAD)" = 3a182c7628ca5d85d08438b5772e0033a5a6b35a
git -C "$ws/common" diff --exit-code HEAD --quiet
export PATH="$ws/prebuilts/clang/host/linux-x86/clang-r596125/bin:$ws/prebuilts/build-tools/linux-x86/bin:$PATH"
build(){ make -s -C "$ws/common" O="$out" ARCH=arm64 LLVM=1 -j16 "$@"; }
build tinyconfig
cfg=("$ws/common/scripts/config" --file "$out/.config")
for feature in PRINTK TTY SERIAL_AMBA_PL011 SERIAL_AMBA_PL011_CONSOLE \
  BLK_DEV_INITRD RD_GZIP COREDUMP BINFMT_ELF BINFMT_SCRIPT DEVTMPFS PROC_FS SYSFS \
  FUTEX SHMEM TMPFS POSIX_TIMERS MULTIUSER FILE_LOCKING ARM_GIC_V3 \
  ARM_PSCI_FW ARM_ARCH_TIMER ARM_AMBA COMPAT_32BIT_TIME; do
  "${cfg[@]}" -e "$feature"
done
extra=()
if [[ ${GUEST_VSOCK:-0} == 1 ]]; then
  extra=(NET UNIX PCI PCI_MSI PCI_HOST_GENERIC ARM_GIC_V3_ITS VIRTIO_MENU
         VIRTIO VIRTIO_PCI VIRTIO_MMIO VSOCKETS VIRTIO_VSOCKETS
         SERIAL_8250 SERIAL_8250_CONSOLE SERIAL_OF_PLATFORM)
  for feature in "${extra[@]}"; do "${cfg[@]}" -e "$feature"; done
fi
build olddefconfig
for feature in PRINTK SERIAL_AMBA_PL011_CONSOLE BLK_DEV_INITRD RD_GZIP BINFMT_ELF ARM_GIC_V3 "${extra[@]}"; do
  grep -qx "CONFIG_$feature=y" "$out/.config" || { echo "Missing $feature" >&2; exit 1; }
done
build Image
ls -l "$out/arch/arm64/boot/Image"

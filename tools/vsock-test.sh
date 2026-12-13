#!/bin/sh
# Run in a private directory containing the test-only guest and initramfs.
# The Android mode uses the app's single-process crosvm profile exclusively
# for the known test kernel. There are no disks or external network devices.
set -eu
umask 077
mode=${1:-}
case "$mode" in
  qemu)
    [ "$(uname -m)" = aarch64 ] && [ -w /dev/kvm ] || exit 2
    set -- qemu-system-aarch64 -M virt,gic-version=3 -cpu host -accel kvm \
        -smp 2 -m 256 -nodefaults -display none -serial stdio -no-reboot \
        -device vhost-vsock-pci,guest-cid=17242 -kernel Image -initrd ram.gz \
        -append 'console=ttyAMA0 panic=1'
    ;;
  android)
    [ "$(getprop ro.product.device)" = chopin ] && [ "$(getprop ro.boot.slot_suffix)" = _a ] || exit 2
    case "$(uname -r)" in 6.18.*-android17-*) ;; *) exit 2;; esac
    [ "$(getenforce)" = Enforcing ] && [ -c /dev/vhost-vsock ] || exit 2
    : "${DROIDVM_LAB:?isolated lab runtime directory}"
    case "$DROIDVM_LAB" in /data/local/tmp/chopin618.????????) ;; *) exit 2;; esac
    export LD_LIBRARY_PATH="$DROIDVM_LAB/usr/lib:$DROIDVM_LAB/lib"
    set -- "$DROIDVM_LAB/usr/bin/crosvm" run --disable-sandbox --name chopin-io \
        --hypervisor kvm --mem 256 --cpus 1 --no-smt --no-balloon --no-usb \
        --no-rng --no-pmu --vsock cid=17242 \
        --serial type=stdout,hardware=serial,num=1,console=true \
        --params 'console=ttyS0 earlycon=uart8250,mmio,0x3f8 panic=1' --initrd ram.gz Image
    ;;
  *) echo "usage: sh vsock-test.sh qemu|android" >&2; exit 2;;
esac
dir=$(mktemp -d ./probe.XXXXXXXX)
sha256sum -c sums >"$dir/hashes.log"
echo "Private logs in $dir"
./vsock --host >"$dir/host.log" 2>&1 &
listener=$!
trap 'kill "$listener" 2>/dev/null || true' EXIT
sleep 0.2
grep -qx VSOCK_READY "$dir/host.log"
guest_rc=0
host_rc=0
timeout -k 2 15 "$@" >"$dir/guest.log" 2>&1 || guest_rc=$?
wait "$listener" || host_rc=$?
trap - EXIT
if [ "$mode" = android ]; then
    cat "$dir/hashes.log" "$dir/host.log" "$dir/guest.log" >"$dir/vsock.log"
    echo "crosvm_exit=$guest_rc host_exit=$host_rc" >>"$dir/vsock.log"
fi
[ "$guest_rc" = 0 ] && [ "$host_rc" = 0 ] || exit 1
grep -x VSOCK_HOST_131072_PASS "$dir/host.log"
tr -d '\r' <"$dir/guest.log" | grep -x VSOCK_GUEST_131072_PASS

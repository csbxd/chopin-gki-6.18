#!/bin/sh
# Run on a dedicated ARM64 KVM test system, in a private directory.
# The negative control intentionally omits the host cache-line invalidation.
set -eu
umask 077
[ -r /dev/kvm ] && [ -w /dev/kvm ] || exit 2
sha256sum -c sums
dest=$(mktemp -d ./kvm-test.XXXXXXXX)
echo "Private logs in $dest"
run_batch() {
    name=$1
    count=$2
    file=$3
    cat /proc/uptime >"$dest/$file.log"
    i=0
    while [ "$i" -lt "$count" ]; do
        if ! "./$name" >>"$dest/$file.log" 2>&1; then
            echo TEST_FAILED >>"$dest/$file.log"
            if [ "$name" != dsb ]; then exit 1; fi
        fi
        i=$((i+1))
    done
    cat /proc/uptime >>"$dest/$file.log"
    [ "$(grep -c '^VHOST /dev/vhost-net ' "$dest/$file.log")" -eq "$count" ]
    printf '%s %s/%s completed\n' "$name" "$(grep -c '^IOEVENTFD_MATCH_DEASSIGN_PASS' "$dest/$file.log" || true)" "$count"
}
uname -r >"$dest/kvm-io.log"
./io-check >>"$dest/kvm-io.log" 2>&1
run_batch dsb 25 dsb
run_batch io-check 20 v2
run_batch io-check 80 repeat

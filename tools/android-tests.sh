#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
: "${ANDROID_SERIAL:?set ANDROID_SERIAL for the chopin handset}"
: "${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME}"
phone(){ adb -s "$ANDROID_SERIAL" "$@"; }
test "$(phone shell getprop ro.product.device)" = chopin
test "$(phone exec-out cat /proc/device-tree/model |tr -d '\000')" = MT6891Z/CZA
test "$(phone shell id -u)" = 0
host=$(uname -m)
[[ "$host" != aarch64 ]] || host=arm64
cc=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-$host/bin/aarch64-linux-android35-clang
mkdir -p local/tests
d=$(phone shell 'mktemp -d /data/local/tmp/chopincheck.XXXXXXXX')
[[ "$d" =~ ^/data/local/tmp/chopincheck\.[A-Za-z0-9]{8}$ ]]
trap 'phone shell "cd $d && for f in kvm sensor graphics codec; do if [ -f \$f ]; then unlink \$f; fi; done; cd / && rmdir $d"' EXIT
run() {
  local name=$1
  shift
  "$cc" -O2 -Wall "test/$name.c" "$@" -o "local/tests/$name" || return 1
  phone push "local/tests/$name" "$d/" >/dev/null || return 1
  phone shell "cd $d && chmod 700 $name && timeout 30 ./$name"
}
phone shell 'uname -r; getenforce; id -u'
fail=0
run kvm || fail=1
run sensor -landroid || fail=1
run graphics -lEGL -lGLESv3 -lvulkan || fail=1
run codec -lmediandk -laaudio || fail=1
phone shell '/data/local/Droidspaces/bin/droidspaces check --json' | tee local/tests/check.json
grep -q '"requirements_met":1' local/tests/check.json
exit "$fail"

#!/bin/bash
# Capture only boot-related images locally. Never collect userdata, modem identities or keys.
set -euo pipefail
umask 077
cd "$(dirname "$0")/.."
dest=local/phone
mkdir -p "$dest"
: "${ANDROID_SERIAL:?Set ANDROID_SERIAL to the USB connected chopin device}"
phone(){ adb -s "$ANDROID_SERIAL" "$@"; }
test "$(phone shell getprop ro.product.device)" = chopin
case "$(phone shell getprop ro.product.model)" in "Redmi Note 10 Pro"|M2104K10AC) :;; *) exit 1;; esac
test "$(phone exec-out cat /proc/device-tree/model | tr -d '\000')" = "MT6891Z/CZA"
test "$(phone shell id -u)" = 0
cd "$dest"
for part in boot_a boot_b dtbo_a dtbo_b vendor_boot_a vendor_boot_b vbmeta_a vbmeta_b vbmeta_system_a vbmeta_system_b vbmeta_vendor_a vbmeta_vendor_b; do
  block=/dev/block/by-name/$part
  size=$(phone shell blockdev --getsize64 "$block")
  (( size>0 && size<=268435456 ))
  sum=$(phone shell sha256sum "$block" | cut -d' ' -f1)
  if [ ! -f "$part.img" ]; then
    phone shell -T "cat $block" > "$part.img.partial"
    test "$(stat -c %s "$part.img.partial")" = "$size"
    echo "$sum  $part.img.partial" | sha256sum --check --quiet
    mv -n "$part.img.partial" "$part.img"
  fi
  echo "$sum  $part.img"|sha256sum -c
done
sha256sum *.img >SHA256SUMS
